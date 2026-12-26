#pragma once
// Persistent phone memory: what a real phone keeps when it is switched off. A directory with
//   c_drive.img  the user file system (C:), a full copy, updated in place
//   flash.sav    the OneNAND blocks the firmware changed (settings in the PMM area, ...): header block + sparse block slots
//   rtc.txt      real-time clock: "<phone clock seconds> <host unix time> <reg 5> <reg 6>"; the clock goes on while the emulator is closed
// Deleting the directory gives a factory-new phone. Changes are written by flush(); a crash loses what came after the last one.
#include <string>
#include <vector>

#include "common/types.h"

namespace taurus {
class Raps2;

class PhoneState {
 public:
  PhoneState(Raps2& m, std::string dir) : m_(m), dir_(std::move(dir)) {}
  // Call after Raps2::power_on() and before the first instruction. Creates the directory if needed.
  bool load(std::string* err);
  // Writes everything changed since the last call. Cheap when nothing changed.
  bool flush();
  // Copies a file from the host into the folder of the phone it belongs in (by its extension). Only before the phone runs.
  bool import_file(const std::string& path, std::string* msg);
  // Files dropped on the window wait in DIR/inbox until the phone starts the next time.
  bool queue_file(const std::string& path, std::string* err);
  void import_queued();
  static void remove_files(const std::string& dir);  // back to factory state

 private:
  Raps2& m_;
  std::string dir_;
  bool c_full_ = true;  // c_drive.img does not exist yet: the first flush writes all of it
  bool failed_ = false;
};

}  // namespace taurus
