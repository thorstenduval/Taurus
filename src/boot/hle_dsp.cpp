// The firmware decodes and mixes all audio on the MCU (audio server, task 0x23; mixer at 0xF0144800..0xF014D000). The DSP only
// receives finished PCM through ring buffers in shared memory and says how far it has read. This file plays that DSP.
//
// ISI messages to device 0x0C, resource 0xF3 (body: byte 0 = stream, byte 1 = message id, then big-endian fields; reply id = id + 1):
//   30 init            -> 31: +4 four buffer offsets, +0x14 their sizes, +0x24 offset and +0x28 size of the fifth (32 bit). Until this answer the mixer never runs.
//   32 open buffer     -> 33: +4 status (1 = error)
//   34 data written    -> 35: +2 buffer, +4 read position, when that many blocks have been played.
//                             Request: +2 buffer, +4 write position (up to 16 blocks may be waiting), +8 number of blocks
//   36 want input data -> 37: +2 buffer, +4 write position (microphone side; the buffer stays silent)
//   3B connect / 3D disconnect -> 3C / 3E: +2 echoed, +4 status; 3F stream parameters -> 40: +2 status; 51 effects -> 52
// Offsets count from the shared-memory base at [0xD9C3E464 + 0x30]; valid range [+0x44, +0x48) = 0x140000..0x1C0000.
#include "boot/hle_dsp.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "boot/hle_inject.h"
#include "machine/raps2.h"

namespace taurus {
namespace boot {
namespace {
constexpr u32 kIsiSend = 0xF03AC42A;    // ISI client send (r0 = message); the router drops messages for the absent DSP
constexpr u32 kShm = 0xD9C3E464;
constexpr u32 kBlock = 0x780;           // playback block: 240 samples (24 bit in 32) left, then 240 right (5 ms at 48 kHz)
constexpr u32 kBlockSamples = kBlock / 8;
constexpr u64 kAhead = Raps2::kCpuHz * 60 / 1000;  // sound kept in hand, so that a busy guest does not cause gaps
constexpr u64 kBlockCycles = Raps2::kCpuHz / 200;
struct Buf { u32 off, size; };
// Order of message 31: playback, microphone, voice playback, voice microphone, microphone at 48 kHz.
constexpr Buf kBuf[5] = {{0x140000, 16 * kBlock}, {0x150000, 16 * kBlock}, {0x160000, 0x2800}, {0x170000, 0x2800}, {0x178000, 16 * kBlock}};

AudioSink g_sink;
u32 g_read_pos = 0;   // playback buffer: next byte to play
u64 g_play_end = 0;  // guest time at which everything handed over so far has been played

u32 be16(const u8* p) { return static_cast<u32>(p[0] << 8 | p[1]); }
u32 be32(const u8* p) { return be16(p) << 16 | be16(p + 2); }
void put32(std::vector<u8>& v, size_t at, u32 x) {
  for (int i = 0; i < 4; ++i) v[at + static_cast<size_t>(i)] = static_cast<u8>(x >> (24 - 8 * i));
}

void play(Raps2& m, u32 blocks) {
  const Buf& b = kBuf[0];
  const u32 base = m.read_guest32(kShm + 0x30) + b.off;
  std::vector<s16> out;
  out.reserve(blocks * kBlockSamples * 2);
  for (u32 n = 0; n < blocks; ++n, g_read_pos = (g_read_pos + kBlock) % b.size) {
    u8 raw[kBlock] = {};
    m.read_guest(base + g_read_pos, raw, sizeof raw);
    auto sample = [&raw](u32 i) {
      s32 v = 0;
      std::memcpy(&v, raw + 4 * i, 4);
      return static_cast<s16>(std::clamp(v >> 8, -32768, 32767));
    };
    for (u32 i = 0; i < kBlockSamples; ++i) {
      out.push_back(sample(i));
      out.push_back(sample(i + kBlockSamples));
    }
  }
  if (g_sink) g_sink(out);
}

bool on_send(Raps2& m, Arm926& c) {
  u8 h[8 + 140] = {};
  if (!m.read_guest(c.reg(0), h, 8) || h[3] != 0xF3) return false;
  u32 len = static_cast<u32>(h[4] | h[5] << 8);  // counted from +6; big-endian on some paths
  if (len > 140) len = be16(h + 4);
  m.read_guest(c.reg(0), h, std::min<size_t>(sizeof h, 6 + len));
  const u8* q = h + 8;
  static const bool log = std::getenv("TAURUS_DSPLOG") != nullptr;
  if (log) {
    std::printf("DSP t=%.4f <-", static_cast<double>(m.now()) / static_cast<double>(Raps2::kCpuHz));
    for (u32 i = 0; i + 2 < len && i < 32; ++i) std::printf(" %02x", q[i]);
    std::printf("\n");
  }
  std::vector<u8> r(16, 0);
  r[0] = q[0];
  r[1] = static_cast<u8>(q[1] + 1);
  u64 due = m.now() + 30000;  // 0.1 ms
  switch (q[1]) {
    case 0x30:
      r.assign(0x2C, 0);
      r[1] = 0x31;
      for (size_t i = 0; i < 5; ++i) {
        put32(r, i < 4 ? 4 + 4 * i : 0x24, kBuf[i].off);
        put32(r, i < 4 ? 0x14 + 4 * i : 0x28, kBuf[i].size);
      }
      g_play_end = 0;
      break;
    case 0x32:  // open (+4 = 2) or close (0)
      if (be16(q + 2) == 0) {
        g_read_pos = 0;
        // The mixer needs the "played" answer for every 34, but one that arrives after the next stream was opened is counted against
        // that one, which then stalls: deliver it before the close is confirmed.
        isi_flush(m, 0xF3, 0x35);
      }
      break;
    case 0x3F: case 0x51:
      break;
    case 0x3B: case 0x3D:
      r[2] = q[2];
      r[3] = q[3];
      break;
    case 0x34: case 0x36: {
      const u32 id = be16(q + 2), pos = be32(q + 4), blocks = std::min(be16(q + 8), 16u);
      r[2] = q[2];
      r[3] = q[3];
      if (q[1] == 0x34 && id == 0) {
        play(m, blocks);
        put32(r, 4, g_read_pos);
        g_play_end = std::max(g_play_end, m.now()) + blocks * kBlockCycles;
        if (g_play_end > due + kAhead) due = g_play_end - kAhead;
      } else {
        put32(r, 4, pos);
        due = m.now() + std::max(blocks, 1u) * kBlockCycles;
      }
      break;
    }
    default:
      return false;  // settings (gains, routing, filters): no answer needed
  }
  std::vector<u8> msg = {0x00, h[2], h[1], 0xF3, 0, 0, h[7], h[6]};
  msg.insert(msg.end(), r.begin(), r.end());
  // With a single stream on the loudspeaker the mixer sleeps after a 35 until message 6A of the audio resource (0x0B) wakes it.
  std::vector<u8> then;
  if (q[1] == 0x34) then = {0x00, h[2], h[1], 0x0B, 0, 0, h[7], h[6], 0x00, 0x6A, 0x00, 0x00};
  isi_inject(m, std::move(msg), due, std::move(then));
  return false;  // the firmware frees the undeliverable message itself
}
}  // namespace

void set_audio_sink(AudioSink sink) { g_sink = std::move(sink); }

void install_dsp_audio(Raps2& m) {
  m.cpu.add_exec_hook(kIsiSend, [&m](Arm926& c) { return on_send(m, c); });
}

}  // namespace boot
}  // namespace taurus
