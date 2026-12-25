#pragma once
#include <algorithm>
#include <cstddef>
#include <vector>

#include "common/types.h"
namespace taurus {
class Raps2;
namespace boot {
// Host image of the C: drive (FAT16 volume), served to the kernel by an HLE patch. `dirty` has one flag per kChunk bytes written
// by the guest. The image is empty when there is no image file.
struct CDrive {
  static constexpr size_t kChunk = 4096;
  std::vector<u8> img, dirty;
  bool any_dirty = false;
  void mark(size_t off, size_t len) {
    for (size_t i = off / kChunk; i <= (off + len - 1) / kChunk && i < dirty.size(); ++i) dirty[i] = 1;
    any_dirty = true;
  }
  void clear_dirty() { std::fill(dirty.begin(), dirty.end(), 0); any_dirty = false; }
};
CDrive& cdrive();  // loads the image on first use

// HLE patches for hardware we do not model (each documented in hle_patches.cpp).
void install_hle_patches(Raps2& m);

// Scans [start, end) of guest memory for Thumb busy-wait loops (`subs rN,rN,#1 ; bhs/bne .-2`) and installs a
// hook that finishes each loop instantly (advancing the cycle counter by the iterations it replaces).
// Returns the number of loops patched.
int accelerate_delay_loops(Raps2& m, u32 start, u32 end);

// Patches for RAP3NAND (the loader extension). Called when its first instruction is reached (it is copied
// to SDRAM by ADA, so it only exists from then on).
void install_loader_patches(Raps2& m);
}  // namespace boot
}  // namespace taurus
