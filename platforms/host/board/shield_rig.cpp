#include "audionode/host/shield_rig.hpp"

namespace audionode::host {

ShieldRig::ShieldRig(const ShieldRigConfig& config, IAudioInput& jack, IAudioOutput* analogOut)
    : config_(config),
      board_(config.board, jack, analogOut),
      shield_(board_.i2c(), board_.pins(), board_.delay()),
      device_(board_.i2s(), config.board.blockFrames) {}

bool ShieldRig::begin(std::string* error) {
    if (!board_.i2s().start()) {
        if (error) *error = "I2S port did not start";
        return false;
    }
    if (!shield_.begin(config_.shield)) {
        if (error) *error = "audio shield startup failed (codec not answering or registers not read back)";
        return false;
    }
    return true;
}

}  // namespace audionode::host
