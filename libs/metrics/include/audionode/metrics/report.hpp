#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "audionode/metrics/stats.hpp"
#include "audionode/metrics/trace_buffer.hpp"

namespace audionode::metrics {

// Provenance of every number in a report; these categories are never interchangeable.
// HostMeasured is real timing taken on the development machine and says nothing about the ESP32-P4.
enum class DataOrigin { Simulated, Estimated, HostMeasured, Measured };

const char* dataOriginName(DataOrigin origin) noexcept;

struct NamedSummary {
    std::string name;
    std::string unit;
    Summary summary;
    std::optional<DataOrigin> origin;  // overrides the report origin (e.g. host CPU timing in a simulation)
};

struct NamedCounter {
    std::string name;
    uint64_t value = 0;
};

struct NamedGauge {
    std::string name;
    std::string unit;
    double value = 0;
};

// Performance/behavior report exportable as JSON or CSV
struct Report {
    std::string title;
    DataOrigin origin = DataOrigin::Simulated;
    std::map<std::string, std::string> metadata;
    std::vector<NamedSummary> distributions;
    std::vector<NamedCounter> counters;
    std::vector<NamedGauge> gauges;

    std::string toJson() const;
    std::string toCsv() const;
};

// Node display names used to label trace processes, indexed by node id
using NodeNames = std::map<uint16_t, std::string>;

// Chrome trace event format; loadable in Perfetto and chrome://tracing
std::string traceToChromeJson(const TraceBuffer& trace, const NodeNames& names = {});

// Flat CSV dump of all recorded trace events
std::string traceToCsv(const TraceBuffer& trace);

}  // namespace audionode::metrics
