#pragma once
// Hooks on the firmware's own printf functions: print the formatted messages on the host.
#include <string>

#include "common/types.h"

namespace taurus {
class Raps2;
namespace dbg {

constexpr u32 kAdaPrintf = 0x08001000 + 0x1908;   // ADA body offset 0x1908
constexpr u32 kLdrEntry = 0x10010400;             // RAP3NAND body starts after its 0x400 header at 0x10010000
constexpr u32 kKernelTrace = 0xF02F9876;       // MCUSW trace printf: r0 = channel, r1 = format, r2.. args
constexpr u32 kLdrPrintf = 0x10010400 + 0x5900;   // RAP3NAND body offset 0x5900

// Installs the ADA hook now and arms the RAP3NAND hook (installed when the PC first reaches kLdrEntry and
// the code there matches the flash image).
void install_fw_hooks(Raps2& m);

// Formats the printf call currently pending in the CPU registers (r0 = format) and returns the text.
std::string format_pending_printf(Raps2& m);

}  // namespace dbg
}  // namespace taurus
