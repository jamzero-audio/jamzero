#pragma once

namespace jamzero::esp {

// Installs the ESP32-P4 kernel of the FIR amp's tube stage (its oversampled curve and low-passes); call once before audio
void registerFirAmpStageP4();

}  // namespace jamzero::esp
