#include "machine/state.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>

#include "boot/hle_patches.h"
#include "common/log.h"
#include "machine/fat16.h"
#include "machine/raps2.h"

namespace taurus {

namespace {
struct Closer { void operator()(std::FILE* f) const { if (f) std::fclose(f); } };
using File = std::unique_ptr<std::FILE, Closer>;
constexpr u32 kSpareBlock = OneNand::kPagesPerBlock * OneNand::kSpareSize;
constexpr u32 kSlot = OneNand::kBlockSize + kSpareBlock;
constexpr u32 kHeader = 4096;  // magic (8 bytes), then from offset 1024 one byte per block: 1 = present
constexpr char kMagic[8] = {'T', 'A', 'U', 'R', 'F', 'L', 'S', '1'};
long slot_off(u32 b) { return static_cast<long>(kHeader + static_cast<u64>(b) * kSlot); }
bool put(std::FILE* f, long off, const void* p, size_t n) { return std::fseek(f, off, SEEK_SET) == 0 && std::fwrite(p, 1, n, f) == n; }
bool get(std::FILE* f, long off, void* p, size_t n) { return std::fseek(f, off, SEEK_SET) == 0 && std::fread(p, 1, n, f) == n; }
}  // namespace

void PhoneState::remove_files(const std::string& dir) {
  std::error_code ec;
  for (const char* n : {"c_drive.img", "flash.sav", "rtc.txt"}) std::filesystem::remove(dir + "/" + n, ec);
}

bool PhoneState::load(std::string* err) {
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);
  if (ec) { *err = "cannot create " + dir_ + ": " + ec.message(); return false; }
  boot::CDrive& c = boot::cdrive();
  if (File f{std::fopen((dir_ + "/c_drive.img").c_str(), "rb")}) {
    std::vector<u8> img(c.img.size());
    std::fseek(f.get(), 0, SEEK_END);
    if (std::ftell(f.get()) != static_cast<long>(img.size()) || !get(f.get(), 0, img.data(), img.size())) {
      *err = dir_ + "/c_drive.img does not match the firmware's C: image (size); move the directory away or use --factory-reset";
      return false;
    }
    c.img = std::move(img);
    c_full_ = false;
  }
  if (File f{std::fopen((dir_ + "/flash.sav").c_str(), "rb")}) {
    std::vector<u8> hdr(kHeader);
    if (!get(f.get(), 0, hdr.data(), hdr.size()) || std::memcmp(hdr.data(), kMagic, 8) != 0) { *err = dir_ + "/flash.sav is damaged"; return false; }
    for (u32 b = 0; b < OneNand::kBlocks; ++b)
      if (hdr[1024 + b] && (!get(f.get(), slot_off(b), m_.nand.main_data() + static_cast<size_t>(b) * OneNand::kBlockSize, OneNand::kBlockSize) ||
                            std::fread(m_.nand.spare_data() + static_cast<size_t>(b) * kSpareBlock, 1, kSpareBlock, f.get()) != kSpareBlock)) {
        *err = dir_ + "/flash.sav is damaged";
        return false;
      }
  }
  if (File f{std::fopen((dir_ + "/rtc.txt").c_str(), "r")}) {
    unsigned long long secs = 0; long long host = 0; unsigned alarm = 0, calib = 0;
    // The firmware trusts the clock only if the alarm (5) and calibration (6) registers still hold what it wrote last.
    const int n = std::fscanf(f.get(), "%llu %lld %x %x", &secs, &host, &alarm, &calib);
    if (n == 4) { m_.pearl.set(5, static_cast<u16>(alarm)); m_.pearl.set(6, static_cast<u16>(calib)); }
    if (n >= 2)
      m_.pearl.set_rtc_seconds(secs + static_cast<u64>(std::max<long long>(0, static_cast<long long>(std::time(nullptr)) - host)));
  }
  TLOG(log::Cat::boot, log::Level::Info, "phone memory: %s", dir_.c_str());
  return true;
}

bool PhoneState::import_file(const std::string& path, std::string* msg) {
  boot::CDrive& c = boot::cdrive();
  const std::string name = std::filesystem::path(path).filename().string(), dir = phone_folder(name);
  std::error_code ec;
  if (c.img.empty()) { *msg = "there is no C: drive image"; return false; }
  if (!std::filesystem::is_regular_file(path, ec)) { *msg = "cannot read " + path; return false; }
  const u64 size = std::filesystem::file_size(path, ec);
  if (ec || size > c.img.size()) { *msg = name + ": too big for the phone"; return false; }
  std::vector<u8> d(static_cast<size_t>(size));
  File f{std::fopen(path.c_str(), "rb")};
  if (!f || std::fread(d.data(), 1, d.size(), f.get()) != d.size()) { *msg = "cannot read " + path; return false; }
  Fat16 fs(c.img, [&c](size_t off, size_t n) { c.mark(off, n); });
  std::string err;
  if (!fs.add(dir, name, d, &err)) { *msg = name + ": " + err; return false; }
  *msg = name + " -> C:" + dir + " (" + std::to_string(fs.free_bytes() >> 20) + " MB free)";
  return true;
}

bool PhoneState::queue_file(const std::string& path, std::string* err) {
  std::error_code ec;
  const std::filesystem::path in = std::filesystem::path(dir_) / "inbox", name = std::filesystem::path(path).filename();
  if (!std::filesystem::is_regular_file(path, ec)) { *err = name.string() + ": not a file"; return false; }
  std::filesystem::create_directories(in, ec);
  std::filesystem::copy_file(path, in / name, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) { *err = name.string() + ": " + ec.message(); return false; }
  return true;
}

void PhoneState::import_queued() {
  std::error_code ec;
  std::vector<std::filesystem::path> v;
  for (const auto& e : std::filesystem::directory_iterator(std::filesystem::path(dir_) / "inbox", ec)) v.push_back(e.path());
  std::sort(v.begin(), v.end());
  std::vector<std::filesystem::path> done;
  for (const auto& p : v) {
    if (p.filename().string()[0] == '.') continue;
    std::string msg;
    const bool ok = import_file(p.string(), &msg);
    std::printf("%s: %s\n", ok ? "added" : "NOT added", msg.c_str());
    done.push_back(p);
  }
  if (!done.empty() && flush())  // the copies go only when the phone's memory is safely written; they are never the only ones
    for (const auto& p : done) std::filesystem::remove(p, ec);
}

bool PhoneState::flush() {
  bool ok = true;
  boot::CDrive& c = boot::cdrive();
  if (!c.img.empty() && (c_full_ || c.any_dirty)) {
    const std::string p = dir_ + "/c_drive.img";
    if (c_full_) {  // first time: complete file, renamed into place when it is whole
      File f{std::fopen((p + ".tmp").c_str(), "wb")};
      bool w = f && put(f.get(), 0, c.img.data(), c.img.size()) && std::fflush(f.get()) == 0;
      f.reset();
      std::error_code ec;
      if (w) std::filesystem::rename(p + ".tmp", p, ec);
      if (w && !ec) { c_full_ = false; c.clear_dirty(); } else ok = false;
    } else {
      File f{std::fopen(p.c_str(), "r+b")};
      bool w = static_cast<bool>(f);
      for (size_t i = 0; w && i < c.dirty.size(); ++i)
        if (c.dirty[i]) {
          const size_t off = i * boot::CDrive::kChunk;
          w = put(f.get(), static_cast<long>(off), &c.img[off], std::min<size_t>(boot::CDrive::kChunk, c.img.size() - off));
        }
      if (w && std::fflush(f.get()) == 0) c.clear_dirty(); else ok = false;
    }
  }
  if (m_.nand.any_dirty_block()) {
    const std::string p = dir_ + "/flash.sav";
    std::vector<u8> hdr(kHeader, 0);
    File f{std::fopen(p.c_str(), "r+b")};
    if (!f || !get(f.get(), 0, hdr.data(), hdr.size())) {
      f.reset(std::fopen(p.c_str(), "w+b"));
      std::fill(hdr.begin(), hdr.end(), 0);
      std::memcpy(hdr.data(), kMagic, 8);
    }
    bool w = static_cast<bool>(f);
    const std::vector<u8>& d = m_.nand.dirty_blocks();
    for (u32 b = 0; w && b < OneNand::kBlocks; ++b)
      if (d[b]) {
        w = put(f.get(), slot_off(b), m_.nand.main_data() + static_cast<size_t>(b) * OneNand::kBlockSize, OneNand::kBlockSize) &&
            std::fwrite(m_.nand.spare_data() + static_cast<size_t>(b) * kSpareBlock, 1, kSpareBlock, f.get()) == kSpareBlock;
        hdr[1024 + b] = 1;
      }
    w = w && put(f.get(), 0, hdr.data(), hdr.size()) && std::fflush(f.get()) == 0;
    if (w) m_.nand.clear_dirty_blocks(); else ok = false;
  }
  if (File f{std::fopen((dir_ + "/rtc.txt").c_str(), "w")})
    std::fprintf(f.get(), "%llu %lld %04x %04x\n", static_cast<unsigned long long>(m_.pearl.rtc_seconds()), static_cast<long long>(std::time(nullptr)),
                 m_.pearl.stored(5), m_.pearl.stored(6));
  else ok = false;
  if (!ok && !failed_) std::fprintf(stderr, "warning: could not save the phone memory in %s\n", dir_.c_str());
  failed_ = !ok;
  return ok;
}

}  // namespace taurus
