#include "audionode/metrics/report.hpp"

#include <cstdio>
#include <set>
#include <string_view>

#include "audionode/metrics/json_writer.hpp"

namespace audionode::metrics {

const char* dataOriginName(DataOrigin origin) noexcept {
    switch (origin) {
        case DataOrigin::Simulated: return "simulated";
        case DataOrigin::Estimated: return "estimated";
        case DataOrigin::HostMeasured: return "host_measured";
        case DataOrigin::Measured: return "measured";
    }
    return "unknown";
}

namespace {

void writeSummary(JsonWriter& w, const Summary& s) {
    w.beginObject();
    w.key("count").value(s.count);
    w.key("dropped").value(s.dropped);
    w.key("min").value(s.min);
    w.key("mean").value(s.mean);
    w.key("p50").value(s.p50);
    w.key("p95").value(s.p95);
    w.key("p99").value(s.p99);
    w.key("p99_9").value(s.p999);
    w.key("max").value(s.max);
    w.endObject();
}

std::string csvField(std::string_view text) {
    if (text.find_first_of(",\"\n") == std::string_view::npos) return std::string(text);
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"') out += '"';
        out += c;
    }
    out += '"';
    return out;
}

std::string num(double v) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
}

// Event name without its _BEGIN/_END suffix, used to pair spans in Perfetto
std::string spanName(const char* name) {
    std::string s(name);
    for (const char* suffix : {"_BEGIN", "_END"}) {
        const std::string suf(suffix);
        if (s.size() > suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0) {
            return s.substr(0, s.size() - suf.size());
        }
    }
    return s;
}

}  // namespace

std::string Report::toJson() const {
    JsonWriter w;
    w.beginObject();
    w.key("title").value(title);
    w.key("data_origin").value(dataOriginName(origin));
    w.key("metadata").beginObject();
    for (const auto& [k, v] : metadata) w.key(k).value(v);
    w.endObject();
    w.key("distributions").beginArray();
    for (const auto& d : distributions) {
        w.beginObject();
        w.key("name").value(d.name);
        w.key("unit").value(d.unit);
        w.key("data_origin").value(dataOriginName(d.origin.value_or(origin)));
        w.key("stats");
        writeSummary(w, d.summary);
        w.endObject();
    }
    w.endArray();
    w.key("counters").beginObject();
    for (const auto& c : counters) w.key(c.name).value(c.value);
    w.endObject();
    w.key("gauges").beginArray();
    for (const auto& g : gauges) {
        w.beginObject();
        w.key("name").value(g.name);
        w.key("unit").value(g.unit);
        w.key("value").value(g.value);
        w.endObject();
    }
    w.endArray();
    w.endObject();
    return w.str();
}

std::string Report::toCsv() const {
    std::string out = "kind,name,unit,data_origin,count,dropped,min,mean,p50,p95,p99,p99_9,max,value\n";
    const std::string origin_name = dataOriginName(origin);
    for (const auto& d : distributions) {
        const Summary& s = d.summary;
        out += "distribution," + csvField(d.name) + "," + csvField(d.unit) + "," +
               dataOriginName(d.origin.value_or(origin)) + "," +
               std::to_string(s.count) + "," + std::to_string(s.dropped) + "," + num(s.min) + "," +
               num(s.mean) + "," + num(s.p50) + "," + num(s.p95) + "," + num(s.p99) + "," +
               num(s.p999) + "," + num(s.max) + ",\n";
    }
    for (const auto& c : counters) {
        out += "counter," + csvField(c.name) + ",count," + origin_name + ",,,,,,,,,," +
               std::to_string(c.value) + "\n";
    }
    for (const auto& g : gauges) {
        out += "gauge," + csvField(g.name) + "," + csvField(g.unit) + "," + origin_name + ",,,,,,,,,," +
               num(g.value) + "\n";
    }
    return out;
}

std::string traceToChromeJson(const TraceBuffer& trace, const NodeNames& names) {
    JsonWriter w;
    w.beginObject();
    w.key("displayTimeUnit").value("ns");
    w.key("traceEvents").beginArray();

    std::set<uint16_t> nodes;
    for (size_t i = 0; i < trace.size(); ++i) nodes.insert(trace.at(i).nodeId);
    for (const uint16_t node : nodes) {
        const auto it = names.find(node);
        w.beginObject();
        w.key("name").value("process_name");
        w.key("ph").value("M");
        w.key("pid").value(static_cast<uint64_t>(node));
        w.key("args").beginObject();
        w.key("name").value(it != names.end() ? it->second : "node " + std::to_string(node));
        w.endObject();
        w.endObject();
    }

    for (size_t i = 0; i < trace.size(); ++i) {
        const TraceEvent& e = trace.at(i);
        const EventPhase phase = eventPhase(e.type);
        const std::string phaseText(1, static_cast<char>(phase));
        w.beginObject();
        w.key("name").value(spanName(eventName(e.type)));
        w.key("ph").value(phaseText);
        w.key("ts").value(static_cast<double>(e.timestampNs) / 1000.0);
        w.key("pid").value(static_cast<uint64_t>(e.nodeId));
        w.key("tid").value(static_cast<uint64_t>(e.core));
        if (phase == EventPhase::Instant) w.key("s").value("t");
        w.key("args").beginObject();
        w.key("block").value(e.blockId);
        if (e.streamId != kNoStream) w.key("stream").value(e.streamId);
        w.key("data").value(e.data);
        if (e.cycles != 0) w.key("cycles").value(e.cycles);
        w.endObject();
        w.endObject();
    }
    w.endArray();
    w.endObject();
    return w.str();
}

std::string traceToCsv(const TraceBuffer& trace) {
    std::string out = "timestamp_ns,node,event,stream,block,core,cycles,data\n";
    for (size_t i = 0; i < trace.size(); ++i) {
        const TraceEvent& e = trace.at(i);
        out += std::to_string(e.timestampNs) + "," + std::to_string(e.nodeId) + "," + eventName(e.type) + ",";
        if (e.streamId != kNoStream) out += std::to_string(e.streamId);
        out += "," + std::to_string(e.blockId) + "," + std::to_string(e.core) + "," +
               std::to_string(e.cycles) + "," + std::to_string(e.data) + "\n";
    }
    return out;
}

}  // namespace audionode::metrics
