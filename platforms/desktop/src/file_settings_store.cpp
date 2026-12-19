#include "jamzero/desktop/file_settings_store.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace jamzero::desktop {

bool FileSettingsStore::load(node::SavedSettings& out) {
    std::ifstream in(path_, std::ios::binary);
    if (!in) return false;
    std::ostringstream text;
    text << in.rdbuf();
    return node::decodeSettings(text.str(), out);
}

bool FileSettingsStore::save(const node::SavedSettings& settings) {
    const std::string temp = path_ + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << node::encodeSettings(settings);
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(temp, path_, ec);  // std::rename does not replace a file on Windows
    return !ec;
}

}  // namespace jamzero::desktop
