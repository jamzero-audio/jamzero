#pragma once

#include "jamzero/testkit/signals.hpp"

namespace jamzero::testkit {

// Direct-form double-precision convolution truncated to the input length
Signal referenceFir(const Signal& input, const Signal& impulseResponse);

}  // namespace jamzero::testkit
