#include <doctest.h>

#include <clap/clap.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "plugin.hpp"
#include "guitar_fixtures.hpp"

namespace fs = std::filesystem;

namespace {

// Sets the plugin's package folder, or unsets it (nullptr)
void setPackageEnv(const char* dir) {
#if defined(_WIN32)
    _putenv_s(kPluginPackageEnv, dir ? dir : "");
#else
    dir ? setenv(kPluginPackageEnv, dir, 1) : unsetenv(kPluginPackageEnv);
#endif
}

// The plugin's package for these tests: the user package the plugin creates, plus a model and a preset that uses it
struct TestPackage {
    fs::path dir;

    TestPackage() {
        dir = fs::temp_directory_path() / ("jamzero-plugin-test-" + std::to_string(std::rand()));
        fs::remove_all(dir);
        fs::create_directories(dir / "models");
        std::ofstream(dir / "models" / "amp.json") << jamzero::testing::loadFixtureText("nam_a2_lite.nam");
        // The plain preset of a new user package, without its noise reduction: an impulse must come out as an impulse
        fs::create_directories(dir / "presets");
        std::ofstream(dir / "presets" / "clean.json")
            << R"({"schema_version": 1, "id": "clean", "name": "Clean", "processors": {"noise": false}})";
        std::ofstream(dir / "config.json") << R"({"schema_version": 1, "device": {"name": "JamZero", "mode": "guitar"},
          "audio": {"sample_rate": 48000, "bit_depth": 24, "block_frames": 64, "output_gain_db": 0},
          "preset": {"id": "clean", "path": "presets/clean.json"}, "presets": [{"id": "clean", "path": "presets/clean.json"}],
          "aoo": {"room": "", "auto_join": false}, "rooms": []})";
        setPackageEnv(dir.string().c_str());
    }
    ~TestPackage() {
        setPackageEnv(nullptr);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A host that offers nothing: the plugin must work without any host extension
const clap_host_t kHost = {CLAP_VERSION_INIT, nullptr, "test host", "jamzero", "", "0", [](const clap_host_t*, const char*) -> const void* { return nullptr; },
                           [](const clap_host_t*) {}, [](const clap_host_t*) {}, [](const clap_host_t*) {}};

const clap_plugin_t* makePlugin() {
    const auto* factory = static_cast<const clap_plugin_factory_t*>(jamzeroClapGetFactory(CLAP_PLUGIN_FACTORY_ID));
    REQUIRE(factory);
    REQUIRE(factory->get_plugin_count(factory) == 1);
    const clap_plugin_t* p = factory->create_plugin(factory, &kHost, kPluginId);
    REQUIRE(p);
    REQUIRE(p->init(p));
    return p;
}

template <class T>
const T* ext(const clap_plugin_t* p, const char* id) {
    return static_cast<const T*>(p->get_extension(p, id));
}

const clap_input_events_t kNoEvents = {nullptr, [](const clap_input_events_t*) -> uint32_t { return 0; },
                                       [](const clap_input_events_t*, uint32_t) -> const clap_event_header_t* { return nullptr; }};
const clap_output_events_t kDropEvents = {nullptr, [](const clap_output_events_t*, const clap_event_header_t*) { return true; }};

// Runs `in` (mono, duplicated on both input channels) through the plugin in blocks of the given sizes, cycling; returns the left output
std::vector<float> run(const clap_plugin_t* p, const std::vector<float>& in, const std::vector<uint32_t>& sizes) {
    std::vector<float> out(in.size(), 0.0f), right(in.size(), 0.0f);
    size_t done = 0;
    for (size_t k = 0; done < in.size(); ++k) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(sizes[k % sizes.size()], in.size() - done));
        float* inCh[2] = {const_cast<float*>(in.data() + done), const_cast<float*>(in.data() + done)};
        float* outCh[2] = {out.data() + done, right.data() + done};
        clap_audio_buffer_t input{inCh, nullptr, 2, 0, 0};
        clap_audio_buffer_t output{outCh, nullptr, 2, 0, 0};
        clap_process_t process{};
        process.steady_time = -1;
        process.frames_count = n;
        process.audio_inputs = &input;
        process.audio_inputs_count = 1;
        process.audio_outputs = &output;
        process.audio_outputs_count = 1;
        process.in_events = &kNoEvents;
        process.out_events = &kDropEvents;
        REQUIRE(p->process(p, &process) == CLAP_PROCESS_CONTINUE);
        done += n;
    }
    return out;
}

struct Buffer {
    std::string bytes;
    size_t read = 0;
};

std::string saveState(const clap_plugin_t* p) {
    Buffer b;
    clap_ostream_t os{&b, [](const clap_ostream_t* s, const void* data, uint64_t size) -> int64_t {
                          static_cast<Buffer*>(s->ctx)->bytes.append(static_cast<const char*>(data), size);
                          return static_cast<int64_t>(size);
                      }};
    REQUIRE(ext<clap_plugin_state_t>(p, CLAP_EXT_STATE)->save(p, &os));
    return b.bytes;
}

bool loadState(const clap_plugin_t* p, const std::string& bytes) {
    Buffer b{bytes, 0};
    clap_istream_t is{&b, [](const clap_istream_t* s, void* data, uint64_t size) -> int64_t {
                          auto* buf = static_cast<Buffer*>(s->ctx);
                          const size_t n = std::min<size_t>(size, buf->bytes.size() - buf->read);
                          std::memcpy(data, buf->bytes.data() + buf->read, n);
                          buf->read += n;
                          return static_cast<int64_t>(n);
                      }};
    return ext<clap_plugin_state_t>(p, CLAP_EXT_STATE)->load(p, &is);
}

}  // namespace

TEST_CASE("the plugin passes a guitar through at the reported latency, at every common host rate and buffer size") {
    TestPackage package;
    for (const uint32_t rate : {44100u, 48000u, 96000u}) {
        for (const std::vector<uint32_t>& sizes : {std::vector<uint32_t>{64}, std::vector<uint32_t>{512}, std::vector<uint32_t>{100, 17, 333, 1}}) {
            const clap_plugin_t* p = makePlugin();
            REQUIRE(p->activate(p, rate, 1, 1024));
            REQUIRE(p->start_processing(p));
            const uint32_t latency = ext<clap_plugin_latency_t>(p, CLAP_EXT_LATENCY)->get(p);
            // The default preset has no amp and no cabinet: an impulse comes out as an impulse, late by the reported latency
            std::vector<float> in(rate / 2, 0.0f);
            const size_t at = rate / 10;
            in[at] = 0.5f;
            const std::vector<float> out = run(p, in, sizes);
            size_t peak = 0;
            for (size_t i = 0; i < out.size(); ++i) {
                if (std::fabs(out[i]) > std::fabs(out[peak])) peak = i;
            }
            CAPTURE(rate);
            CAPTURE(sizes[0]);
            CAPTURE(latency);
            CHECK(std::fabs(out[peak]) > 0.2f);
            CHECK(std::llabs(static_cast<long long>(peak - at) - static_cast<long long>(latency)) <= 1);
            for (const float v : out) REQUIRE(std::isfinite(v));
            if (rate == 48000) CHECK(latency == 63);  // one block minus a frame, no conversion
            else CHECK(latency < rate / 250);         // under 4 ms with the converters
            p->stop_processing(p);
            p->deactivate(p);
            p->destroy(p);
        }
    }
}

TEST_CASE("the plugin keeps the preset, its unsaved edits and the levels in the host's project") {
    TestPackage package;
    std::string saved;
    {
        const clap_plugin_t* p = makePlugin();
        REQUIRE(p->activate(p, 48000, 1, 512));
        saved = saveState(p);
        CHECK(saved.find("\"preset\":\"clean\"") != std::string::npos);
        CHECK(saved.find("edits") == std::string::npos);  // nothing edited yet
        p->destroy(p);
    }
    // A project saved with another model chosen and the volume lowered, loaded into a fresh instance
    const clap_plugin_t* a = makePlugin();
    REQUIRE(a->activate(a, 48000, 1, 512));
    std::vector<float> sine(24000);
    for (size_t i = 0; i < sine.size(); ++i) sine[i] = 0.3f * static_cast<float>(std::sin(2.0 * 3.14159265 * 220.0 * static_cast<double>(i) / 48000.0));
    const auto rms = [](const std::vector<float>& v) {
        double e = 0;
        for (size_t i = v.size() / 2; i < v.size(); ++i) e += static_cast<double>(v[i]) * v[i];
        return std::sqrt(e / static_cast<double>(v.size() / 2));
    };
    const double dry = rms(run(a, sine, {256}));
    std::string edited = saved;
    const std::string doc = R"({\"schema_version\": 1, \"id\": \"clean\", \"name\": \"Clean\", \"model\": {\"path\": \"models/amp.json\"}, \"output_gain_db\": -7})";
    edited.replace(edited.size() - 1, 1, ",\"edits\":\"" + doc + "\",\"volume_db\":-9}");
    REQUIRE(loadState(a, edited));
    const std::string again = saveState(a);
    CHECK(again.find("models/amp.json") != std::string::npos);  // the restored edits are still unsaved edits
    CHECK(again.find("\"volume_db\":-9") != std::string::npos);
    const double wet = rms(run(a, sine, {256}));
    CHECK(std::fabs(20.0 * std::log10(wet / dry)) > 1.0);  // the amp and the levels change the sound
    a->destroy(a);

    // Garbage and states of other plugins are refused
    const clap_plugin_t* b = makePlugin();
    CHECK_FALSE(loadState(b, "not json"));
    CHECK_FALSE(loadState(b, R"({"format":"something else","version":1})"));
    b->destroy(b);
}

TEST_CASE("several instances run side by side and each opens its own editor") {
    TestPackage package;
    const clap_plugin_t* a = makePlugin();
    const clap_plugin_t* b = makePlugin();
    REQUIRE(a->activate(a, 44100, 1, 256));
    REQUIRE(b->activate(b, 48000, 1, 256));
    const auto* gui = ext<clap_plugin_gui_t>(a, CLAP_EXT_GUI);
    REQUIRE(gui);
    const char* api = nullptr;
    bool floating = true;
    REQUIRE(gui->get_preferred_api(a, &api, &floating));
    CHECK_FALSE(floating);
    CHECK_FALSE(gui->is_api_supported(a, api, true));
    REQUIRE(gui->create(a, api, false));
    REQUIRE(gui->create(b, api, false));
    uint32_t w = 0, h = 0;
    REQUIRE(gui->get_size(a, &w, &h));
    CHECK(w == 640);
    CHECK(h == 480);
    w = 1000;
    h = 10;
    REQUIRE(gui->adjust_size(a, &w, &h));
    CHECK(h == 750);  // the panel's aspect ratio
    std::vector<float> in(4410, 0.1f);
    run(a, in, {256});
    run(b, in, {256});
    gui->destroy(a);
    gui->destroy(b);
    // An editor can be opened again after the others are gone
    REQUIRE(gui->create(b, api, false));
    gui->destroy(b);
    a->destroy(a);
    b->destroy(b);
}

TEST_CASE("a host rate the converter cannot take passes the sound through instead of failing") {
    TestPackage package;
    const clap_plugin_t* p = makePlugin();
    REQUIRE(p->activate(p, 1235, 1, 256));
    CHECK(ext<clap_plugin_latency_t>(p, CLAP_EXT_LATENCY)->get(p) == 0);
    std::vector<float> in(1000, 0.25f);
    const std::vector<float> out = run(p, in, {256});
    CHECK(out[500] == 0.25f);
    p->destroy(p);
}
