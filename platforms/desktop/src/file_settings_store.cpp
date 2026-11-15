#include "audionode/desktop/file_settings_store.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace audionode::desktop {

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
    return std::rename(temp.c_str(), path_.c_str()) == 0;
}

}  // namespace audionode::desktop
