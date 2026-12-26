// Adding files to the phone's FAT16 drive.
#include <cstring>
#include <map>

#include "check.h"
#include "common/bits.h"
#include "machine/fat16.h"

using namespace taurus;

namespace {
// 16 MB, 2 KB clusters, 2 FATs, 512 root entries, one folder "/sub" (cluster 2) whose cluster is full except for `room` entries.
std::vector<u8> volume(u32 room) {
  std::vector<u8> v(16u << 20, 0);
  v[11] = 0; v[12] = 2; v[13] = 4; v[14] = 1; v[16] = 2; v[18] = 2;  // 512 bytes/sector, 4 sectors/cluster, 1 reserved, 512 root entries
  store_le16(&v[19], 32768); store_le16(&v[22], 32);
  v[510] = 0x55; v[511] = 0xAA;
  for (u32 f : {512u, 512u + 32 * 512}) { store_le16(&v[f], 0xFFF8); store_le16(&v[f + 2], 0xFFFF); store_le16(&v[f + 4], 0xFFFF); }
  const size_t root = 512 + 64 * 512, data = root + 512 * 32;
  std::memcpy(&v[root], "SUB        ", 11);
  v[root + 11] = 0x10;
  store_le16(&v[root + 26], 2);
  for (u32 i = 0; i < 64 - room; ++i) {
    char n[12];
    std::snprintf(n, sizeof n, "OLD%05uTXT", i);
    std::memcpy(&v[data + i * 32], n, 11);
    v[data + i * 32 + 11] = 0x20;
  }
  return v;
}
}  // namespace

TEST(fat16_add_files) {
  for (u32 room : {64u, 5u, 1u, 0u}) {  // fits, run touches the end, name spans two clusters, directory must grow first
    std::vector<u8> v = volume(room), before = v;
    std::vector<u8> dirty(v.size(), 0);
    Fat16 fs(v, [&](size_t o, size_t n) { std::memset(&dirty[o], 1, n); });
    CHECK(fs.ok());
    const u64 free0 = fs.free_bytes();
    std::map<std::string, std::vector<u8>> files;
    std::string err;
    u32 seed = room;
    for (u32 i = 0; i < 60; ++i) {
      const std::string name = i % 3 ? "Some longer name number " + std::to_string(i) + ".jar" : "s" + std::to_string(i) + ".mid";
      std::vector<u8> d(i == 5 ? 0 : i == 6 ? 2048 : (seed = seed * 1103515245u + 12345) % 9000);
      for (u8& b : d) b = static_cast<u8>((seed = seed * 1103515245u + 12345) >> 16);
      CHECK(fs.add("/sub", name, d, &err));
      files[name] = d;
    }
    for (auto& f : files) {
      std::vector<u8> got;
      CHECK(fs.read("/SUB", f.first, &got));
      CHECK(got == f.second);
    }
    for (u32 i = 0; i < 64 - room; ++i) CHECK(fs.exists("/sub", "old" + std::string(5 - std::to_string(i).size(), '0') + std::to_string(i) + ".txt"));
    CHECK(!std::memcmp(&v[512], &v[512 + 32 * 512], 32 * 512));  // both FATs agree
    CHECK(fs.free_bytes() < free0);
    bool reported = true;
    for (size_t i = 0; i < v.size(); ++i) reported &= v[i] == before[i] || dirty[i];
    CHECK(reported);
  }
}

TEST(fat16_refuses_cleanly) {
  std::vector<u8> v = volume(64);
  Fat16 fs(v, nullptr);
  std::string err;
  CHECK(fs.add("/sub", "a.mid", {1, 2, 3}, &err));
  const std::vector<u8> before = v;
  CHECK(!fs.add("/sub", "A.MID", {4}, &err));                              // exists
  CHECK(!fs.add("/nope", "b.mid", {4}, &err));                             // no such folder
  CHECK(!fs.add("/sub", "big.jar", std::vector<u8>(17u << 20), &err));     // does not fit
  CHECK(v == before);
  std::vector<u8> junk(1u << 20, 0);
  CHECK(!Fat16(junk, nullptr).ok());
}

TEST(fat16_names) {
  std::vector<u8> v = volume(64);
  Fat16 fs(v, nullptr);
  std::string err;
  std::vector<u8> got;
  CHECK(fs.add("/sub", "a:b?.mid", {1}, &err));
  CHECK(fs.read("/sub", "a_b_.mid", &got));
  CHECK(fs.add("/sub", "\xC3\x9C" "ber caf\xC3\xA9.mid", {2}, &err));
  CHECK(fs.read("/sub", "\xC3\x9C" "ber caf\xC3\xA9.mid", &got) && got[0] == 2);
  CHECK(phone_folder("Game.JAR") == "/predefjava/predefgames");
  CHECK(phone_folder("noext") == "/predefgallery/predeffilereceived");
}
