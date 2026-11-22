// Resampler dot-product kernel on the ESP32-P4 PIE vector unit; bit-exact with resampleDotPortable
#pragma once

namespace jamzero::esp {

// Registers the PIE kernel for every player::Resampler; call before audio starts
void registerResamplePie();

}  // namespace jamzero::esp
