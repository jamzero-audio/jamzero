#include <doctest.h>

#include <numeric>
#include <string>
#include <vector>

#include "audionode/metrics/json_writer.hpp"
#include "audionode/metrics/report.hpp"
#include "audionode/metrics/stats.hpp"
#include "audionode/metrics/trace_buffer.hpp"

using namespace audionode::metrics;

TEST_CASE("summarize computes nearest-rank percentiles") {
    std::vector<double> v(1000);
    std::iota(v.begin(), v.end(), 1.0);
    const Summary s = summarize(v);
    CHECK(s.count == 1000);
    CHECK(s.min == 1.0);
    CHECK(s.max == 1000.0);
    CHECK(s.mean == doctest::Approx(500.5));
    CHECK(s.p50 == 500.0);
    CHECK(s.p95 == 950.0);
    CHECK(s.p99 == 990.0);
    CHECK(s.p999 == 999.0);
}

TEST_CASE("summarize handles empty and single-sample input") {
    CHECK(summarize({}).count == 0);
    const Summary one = summarize({7.0});
    CHECK(one.min == 7.0);
    CHECK(one.p999 == 7.0);
}

TEST_CASE("SampleRecorder drops and counts samples beyond its capacity") {
    SampleRecorder rec(3);
    for (int i = 0; i < 5; ++i) rec.add(i);
    const Summary s = rec.summarize();
    CHECK(s.count == 3);
    CHECK(s.dropped == 2);
    CHECK(s.max == 2.0);
    rec.clear();
    CHECK(rec.size() == 0);
}

TEST_CASE("TraceBuffer records, drops on overflow and clears") {
    TraceBuffer trace(2);
    trace.record(EventType::AUDIO_PROCESS_BEGIN, 100, 1, 7);
    trace.record(EventType::AUDIO_PROCESS_END, 200, 1, 7, 3, 42, 1, 99);
    trace.record(EventType::AUDIO_UNDERRUN, 300, 1, 8);
    CHECK(trace.size() == 2);
    CHECK(trace.dropped() == 1);
    CHECK(trace.at(1).streamId == 3);
    CHECK(trace.at(1).cycles == 99);
    CHECK(trace.at(1).core == 1);
    trace.clear();
    CHECK(trace.size() == 0);
    CHECK(trace.dropped() == 0);
}

TEST_CASE("event names and phases are stable") {
    CHECK(std::string(eventName(EventType::AOO_PACKET_SEND)) == "AOO_PACKET_SEND");
    CHECK(eventPhase(EventType::LSTM_PROCESS_BEGIN) == EventPhase::Begin);
    CHECK(eventPhase(EventType::LSTM_PROCESS_END) == EventPhase::End);
    CHECK(eventPhase(EventType::UI_UPDATE) == EventPhase::Instant);
}

TEST_CASE("JsonWriter produces valid nested JSON with escaping") {
    JsonWriter w;
    w.beginObject();
    w.key("a").value(1);
    w.key("s").value("q\"uote\n");
    w.key("arr").beginArray();
    w.value(1.5);
    w.value(true);
    w.beginObject();
    w.key("x").value(uint64_t{2});
    w.endObject();
    w.endArray();
    w.endObject();
    CHECK(w.str() == R"({"a":1,"s":"q\"uote\n","arr":[1.5,true,{"x":2}]})");
}

TEST_CASE("Report always states its data origin") {
    Report r;
    r.title = "t";
    r.origin = DataOrigin::Simulated;
    r.distributions.push_back({"cost", "ns", summarize({1, 2, 3}), DataOrigin::HostMeasured});
    r.counters.push_back({"underruns", 4});
    r.gauges.push_back({"fill", "ratio", 0.5});

    const std::string json = r.toJson();
    CHECK(json.find("\"data_origin\":\"simulated\"") != std::string::npos);
    CHECK(json.find("\"data_origin\":\"host_measured\"") != std::string::npos);
    CHECK(json.find("\"underruns\":4") != std::string::npos);

    const std::string csv = r.toCsv();
    CHECK(csv.find("distribution,cost,ns,host_measured") != std::string::npos);
    CHECK(csv.find("counter,underruns,count,simulated") != std::string::npos);
}

TEST_CASE("Chrome trace export pairs begin/end spans") {
    TraceBuffer trace(8);
    trace.record(EventType::AUDIO_PROCESS_BEGIN, 1000, 0, 1);
    trace.record(EventType::AUDIO_PROCESS_END, 2000, 0, 1);
    trace.record(EventType::AOO_PACKET_SEND, 2500, 0, 1, kNoStream, 128);
    const std::string json = traceToChromeJson(trace, {{0, "node A"}});
    CHECK(json.find("\"name\":\"AUDIO_PROCESS\"") != std::string::npos);
    CHECK(json.find("\"ph\":\"B\"") != std::string::npos);
    CHECK(json.find("\"ph\":\"E\"") != std::string::npos);
    CHECK(json.find("node A") != std::string::npos);
    CHECK(traceToCsv(trace).find("AOO_PACKET_SEND") != std::string::npos);
}
