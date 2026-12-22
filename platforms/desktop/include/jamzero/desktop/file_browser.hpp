#pragma once

#include <string>

namespace jamzero::desktop {

// Shows a folder in the computer's file browser (Finder, Explorer, the desktop's file manager), creating it when missing.
// With `select` (an entry of that folder) the entry is highlighted where the system can (Finder, Explorer).
// The browser runs as its own process; nothing waits for it. False with a reason when it cannot be started.
bool openInFileBrowser(const std::string& folder, std::string* error = nullptr, const std::string& select = {});

// Shows a package: its presets, models, impulses and tracks folders are created when missing, then the package folder is opened with
// `highlight` ("presets", "models"...) selected
bool showPackageInFileBrowser(const std::string& packageRoot, const std::string& highlight, std::string* error = nullptr);

// Opens an https:// address in the default browser, without a shell; false with a reason for any other address
bool openUrl(const std::string& url, std::string* error = nullptr);

// Absolute path of the package folder `packageFolder` ("presets/Blues") below `packageRoot`; empty when the name is not a
// plain package path
std::string packageFolderPath(const std::string& packageRoot, const std::string& packageFolder);

}  // namespace jamzero::desktop
