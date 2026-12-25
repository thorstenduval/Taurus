#pragma once
// ISI message injection into the running firmware (used to play the modem / other absent devices).
#include <vector>

#include "common/types.h"
namespace taurus {
class Raps2;
namespace boot {
// Queued messages are delivered by calling the firmware's own allocator and ISI router in the context of whatever task is running, at a
// moment when that task could also be preempted; its registers are saved and it carries on as if nothing had happened.
void install_isi_injector(Raps2& m);
// Queues one ISI message: `hdr_body` = 8 header bytes (media, rcv_dev, snd_dev, resource, len16 LE, rcv_obj, snd_obj)
// followed by the body (transaction, message id, data). The length field is filled in. Delivered at/after cycle `due`.
// `then` is a second message, queued once the first one has been routed. Two separate calls do not guarantee that order: the task
// delivering the first can be preempted by one that delivers the second.
void isi_inject(Raps2& m, std::vector<u8> hdr_body, u64 due = 0, std::vector<u8> then = {});
// Makes queued messages of this resource and message id due now.
void isi_flush(Raps2& m, u8 resource, u8 id);
}  // namespace boot
}  // namespace taurus
