#include "jamzero/control/json.hpp"

#include <cstdlib>

namespace jamzero::control {

namespace {

JsonHeap gHeap{&std::malloc, &std::free};

}  // namespace

void setJsonHeap(const JsonHeap& heap) {
    gHeap.allocate = heap.allocate ? heap.allocate : &std::malloc;
    gHeap.release = heap.release ? heap.release : &std::free;
}

const JsonHeap& jsonHeap() {
    return gHeap;
}

}  // namespace jamzero::control
