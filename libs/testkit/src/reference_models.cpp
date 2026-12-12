#include "jamzero/testkit/reference_models.hpp"

#include <algorithm>

namespace jamzero::testkit {

Signal referenceFir(const Signal& input, const Signal& ir) {
    Signal out(input.size());
    for (size_t n = 0; n < input.size(); ++n) {
        double acc = 0.0;
        const size_t taps = std::min(ir.size(), n + 1);
        for (size_t t = 0; t < taps; ++t) acc += static_cast<double>(ir[t]) * input[n - t];
        out[n] = static_cast<float>(acc);
    }
    return out;
}

}  // namespace jamzero::testkit
