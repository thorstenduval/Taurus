#pragma once
// Adds files to a FAT16 volume held in memory (the phone's C: drive). Only while the phone is off: the firmware caches the FAT and directories.
#include <functional>
#include <string>
#include <vector>

#include "common/types.h"

namespace taurus {

class Fat16 {
 public:
  // `written(offset, length)` is told about every changed range.
  Fat16(std::vector<u8>& img, std::function<void(size_t, size_t)> written);
  bool ok() const { return ok_; }
  u64 free_bytes() const;
  bool exists(const std::string& dir, const std::string& name) const;
  // Writes a new file. `dir` ("/a/b") must exist; `name` is UTF-8 and gets a long-name entry. Fails without changing anything.
  bool add(const std::string& dir, const std::string& name, const std::vector<u8>& data, std::string* err);
  bool read(const std::string& dir, const std::string& name, std::vector<u8>* data) const;

 private:
  struct Entry { std::u16string name; std::string short_name; u8 attr; u32 cluster, size; };
  bool list(const std::string& dir, std::vector<Entry>* out, u32* cluster) const;  // cluster 0 = root directory
  std::vector<size_t> slots(u32 cluster) const;                                    // image offsets of the directory's 32-byte entries
  std::vector<Entry> entries(u32 cluster) const;
  size_t cluster_off(u32 c) const { return data_ + static_cast<size_t>(c - 2) * csize_; }
  u32 fat(u32 c) const;
  void set_fat(u32 c, u32 v);
  void put(size_t off, const u8* p, size_t n);

  std::vector<u8>& img_;
  std::function<void(size_t, size_t)> written_;
  bool ok_ = false;
  size_t fat_ = 0, fat_len_ = 0, root_ = 0, data_ = 0, csize_ = 0;
  u32 nfats_ = 0, root_entries_ = 0, clusters_ = 0;
};

// Where a file from the host belongs on the phone, by its extension.
std::string phone_folder(const std::string& file_name);

}  // namespace taurus
