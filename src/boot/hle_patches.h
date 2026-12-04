#pragma once
#include "common/types.h"
namespace taurus {
class Raps2;
namespace boot {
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
