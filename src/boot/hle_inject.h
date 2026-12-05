#pragma once
// ISI message injection into the running firmware (used to play the modem / other absent devices).
#include <vector>

#include "common/types.h"
namespace taurus {
class Raps2;
namespace boot {
// Hooks the kernel so that queued messages are delivered by calling the firmware's own allocator and ISI router from
// inside a task context (at the entry of the kernel receive function 0xF047408E): the registers are saved, the
// calls run, and the task carries on as if nothing had happened.
void install_isi_injector(Raps2& m);
// Queues one ISI message: `hdr_body` = 8 header bytes (media, rcv_dev, snd_dev, resource, len16 LE, rcv_obj, snd_obj)
// followed by the body (transaction, message id, data). The length field is filled in. Delivered at/after cycle `due`.
void isi_inject(Raps2& m, std::vector<u8> hdr_body, u64 due = 0);
}  // namespace boot
}  // namespace taurus
