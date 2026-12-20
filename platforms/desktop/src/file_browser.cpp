#include "jamzero/desktop/file_browser.hpp"

#include <filesystem>

#include "jamzero/config/paths.hpp"

#if defined(_WIN32)
#include "jamzero/windows_api.hpp"

#include <shellapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace jamzero::desktop {

namespace fs = std::filesystem;

std::string packageFolderPath(const std::string& packageRoot, const std::string& packageFolder) {
    if (packageFolder.empty()) return packageRoot;
    if (!config::validatePackagePath(packageFolder, 256)) return {};
    return (fs::path(packageRoot) / packageFolder).string();
}

bool openInFileBrowser(const std::string& folder, std::string* error, const std::string& select) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (folder.empty()) return fail("no folder");
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!fs::is_directory(folder, ec)) return fail(folder + ": not a folder");
    const fs::path selected = select.empty() ? fs::path() : fs::path(folder) / select;
    [[maybe_unused]] const bool reveal = !select.empty() && fs::exists(selected, ec);
#if defined(_WIN32)
    const std::wstring params = reveal ? L"/select,\"" + selected.wstring() + L"\"" : L"\"" + fs::path(folder).wstring() + L"\"";
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL));
    return result > 32 ? true : fail("cannot start the file browser");
#else
#if defined(__APPLE__)
    const char* program = "open";
    // -R shows the folder that holds the entry, with the entry selected
    const std::string target = reveal ? selected.string() : folder;
    char* argv[] = {const_cast<char*>(program), const_cast<char*>(reveal ? "-R" : target.c_str()), reveal ? const_cast<char*>(target.c_str()) : nullptr,
                    nullptr};
#else
    const char* program = "xdg-open";
    // No common way to select an entry: the folder itself
    char* argv[] = {const_cast<char*>(program), const_cast<char*>(folder.c_str()), nullptr};
#endif
    // No shell: the folder name is one argument whatever it contains
    pid_t pid = 0;
    if (posix_spawnp(&pid, program, nullptr, nullptr, argv, environ) != 0) return fail(std::string("cannot start ") + program);
    // `open` and `xdg-open` hand the folder to the browser and exit at once; reap them so no zombie is left
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? true : fail(std::string(program) + " failed");
#endif
}

bool showPackageInFileBrowser(const std::string& packageRoot, const std::string& highlight, std::string* error) {
    std::error_code ec;
    for (const char* sub : {"presets", "models", "impulses"}) fs::create_directories(fs::path(packageRoot) / sub, ec);
    if (!highlight.empty() && !config::validatePackagePath(highlight, 256)) {
        if (error) *error = highlight + ": not a package folder";
        return false;
    }
    return openInFileBrowser(packageRoot, error, highlight);
}

}  // namespace jamzero::desktop
