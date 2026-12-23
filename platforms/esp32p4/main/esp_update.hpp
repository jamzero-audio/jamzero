#pragma once

#include <string>

#include "jamzero/ui/backend.hpp"

namespace jamzero::esp {

// The firmware's update from the project's releases (jamzero/update/updater.hpp), over HTTPS, into the slot that does not run.
// Call once, after startCommandTask: the flash is written on the control task (its stack is in internal RAM), the download has a task of its own
bool startUpdater();

// Any thread; nothing is looked for or installed unless asked
ui::UpdateInfo updateInfo();
bool checkForUpdate();
bool installUpdate();
// A preset of jamzero.audio by its code, downloaded on the same task (jamzero/update/preset_download.hpp)
ui::PresetDownloadInfo presetDownload();
bool downloadPreset(const std::string& code);
std::string takePreset();
// Starts the board again (on the new firmware once one is installed)
void restartBoard();

}  // namespace jamzero::esp
