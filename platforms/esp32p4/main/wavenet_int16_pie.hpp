#pragma once

namespace audionode::guitar {

// Registers the PIE layer kernels for 3 and 8 channels; call before building WaveNet int16 engines
void registerWaveNetInt16Pie();

}  // namespace audionode::guitar
