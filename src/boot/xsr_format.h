#pragma once
// Synthetic XSR/BML on-flash metadata (see docs/boot.md "XSR reservoir").
// The firmware package only contains the code/data partitions; a flashed phone also has BML management
// blocks in the reservoir at the end of the OneNAND (blocks 1000..1023) that the package lacks. RAP3NAND's BML
// refuses to open the volume without them ("BML Open error: 801A0000"), so we create minimal ones.
#include "hw/onenand.h"

namespace taurus {
namespace boot {

// Writes the reservoir headers if blocks 1000.. are blank. Returns true if anything was written.
bool synthesize_xsr_metadata(OneNand& nand);

}  // namespace boot
}  // namespace taurus
