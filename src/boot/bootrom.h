#pragma once
// HLE boot ROM: what the SoC's mask ROM would have done before jumping to ADA (docs/boot.md section 2).
#include "common/types.h"

namespace taurus {
class Raps2;
namespace boot {

constexpr u32 kRomBase = 0xFFFF0000;
constexpr u32 kRomSize = 0x10000;
constexpr u32 kRomGateway = 0xFFFF0808;  // Thumb entry of the secure-service gateway (called via 0xFFFF0809)
constexpr u32 kRomServiceV = 0xFFFF080C; // secure service call with arguments passed by pointer (Thumb)
constexpr u32 kAdaLoadAddr = 0x08001000;
constexpr u32 kAdaFlashBody = 0xA1200, kAdaFlashEnd = 0xA3000;
constexpr u32 kKeysFlash = 0xA0800, kKeysSize = 0x600, kKeysAddr = 0x08000300;

// Maps the ROM, writes ROM info + ADA + keys into on-chip RAM, resets the CPU to the ADA entry.
void install(Raps2& m);

// Applies the HLE policy for one gateway call; exposed for tests. Returns r0.
u32 gateway_call(Raps2& m);

}  // namespace boot
}  // namespace taurus
