#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <doctest.h>
#include "jamzero/crypto/crypto.hpp"
#include "jamzero/update/app_check.hpp"
#include "jamzero/update/preset_download.hpp"
#include "jamzero/update/updater.hpp"

using namespace jamzero;
using namespace jamzero::update;

namespace {

constexpr const char* kUrl = "https://api.example/releases/latest";
const std::string kFiles = "https://files.example/";

std::string sha256Hex(const std::string& data) {
    uint8_t hash[32];
    crypto::sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size(), hash);
    std::string out;
    for (const uint8_t b : hash) {
        out += "0123456789abcdef"[b >> 4];
        out += "0123456789abcdef"[b & 15];
    }
    return out;
}

// A file as GitHub's API describes it
std::string asset(const std::string& name, const std::string& data) {
    return "{\"name\":\"" + name + "\",\"state\":\"uploaded\",\"uploader\":{\"id\":1},\"size\":" + std::to_string(data.size()) +
           ",\"digest\":\"sha256:" + sha256Hex(data) + "\",\"browser_download_url\":\"" + kFiles + name + "\"}";
}

std::string describe(const std::string& tag, const std::string& assets) {
    return "{\"url\":\"https://api.example/1\",\"tag_name\":\"" + tag + "\",\"draft\":false,\"assets\":[" + assets + "],\"body\":\"Notes\"}";
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    REQUIRE(text.find(from) != std::string::npos);
    return text.replace(text.find(from), from.size(), to);
}

// A release in memory, given in parts of 1000 bytes
struct FakeSource : ISource {
    std::map<std::string, std::string> files;
    std::string cutFile;  // this one stops half way
    bool fetch(const std::string& name, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) override {
        const auto it = files.find(name);
        if (it == files.end()) {
            *error = "not found";
            return false;
        }
        const size_t end = name == cutFile ? it->second.size() / 2 : it->second.size();
        for (size_t i = 0; i < end; i += 1000) {
            if (!sink(reinterpret_cast<const uint8_t*>(it->second.data()) + i, std::min<size_t>(1000, end - i))) return false;
        }
        if (name != cutFile) return true;
        *error = "connection lost";
        return false;
    }
};

struct FakeTarget : ITarget {
    std::string slot[2];
    Part part = Part::Package;
    uint32_t room = 1u << 20;
    int aborted = 0;
    bool active = false, full = false;
    uint32_t capacity(Part) override { return room; }
    bool begin(Part p, uint32_t, std::string*) override {
        part = p;
        slot[static_cast<int>(p)].clear();
        return true;
    }
    bool write(const uint8_t* data, size_t size, std::string* error) override {
        if (full) {
            *error = "flash write failed";
            return false;
        }
        slot[static_cast<int>(part)].append(reinterpret_cast<const char*>(data), size);
        return true;
    }
    bool end(std::string*) override { return true; }
    void abort() override { ++aborted; }
    bool activate(std::string*) override { return active = true; }
};

const std::string kFirmwareUrl = kFiles + kFirmwareName, kPackageUrl = kFiles + kPackageName;

struct Fixture {
    FakeSource source;
    FakeTarget target;
    explicit Fixture(const std::string& version) {
        const std::string firmware(5500, 'f'), package(2500, 'p');
        source.files[kFirmwareUrl] = firmware;
        source.files[kPackageUrl] = package;
        source.files[kUrl] = describe("v" + version, asset("JamZero-macOS.zip", "zip") + "," + asset(kFirmwareName, firmware) + "," + asset(kPackageName, package));
    }
};

}  // namespace

TEST_CASE("Versions compare as numbers") {
    CHECK(isNewer("0.2.0", "0.1.9"));
    CHECK(isNewer("0.10.0", "0.9.0"));
    CHECK(isNewer("1.0.0", "0.99.99"));
    CHECK_FALSE(isNewer("0.1.0", "0.1.0"));
    CHECK_FALSE(isNewer("0.1.0", "0.2.0"));
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "1.2.x", "-1.2.3", "1..3", "01.2.3", "9999999999.0.0"}) CHECK_FALSE(isNewer(bad, "0.0.1"));
    CHECK_FALSE(isNewer("1.0.0", "unknown"));
}

TEST_CASE("GitHub's description of a release is read") {
    Fixture f("0.2.0");
    const std::string text = f.source.files[kUrl];
    Release r;
    std::string error;
    REQUIRE_MESSAGE(readRelease(text, r, &error), error);
    CHECK(r.version == "0.2.0");
    CHECK(r.firmware.url == kFirmwareUrl);
    CHECK(r.firmware.size == 5500);
    CHECK(r.package.size == 2500);
    CHECK(r.package.hash != r.firmware.hash);

    for (size_t n = 0; n < text.size(); ++n) CHECK_FALSE(readRelease(text.substr(0, n), r, &error));
    for (const char* bad : {"<html></html>", "[]", "null", "{}", "{\"tag_name\":3,\"assets\":[]}", "{\"tag_name\":\"v1.0.0\",\"assets\":{}}",
                            "{\"tag_name\":\"v1.0.0\",\"assets\":[1,null,{}]}"}) {
        CHECK_FALSE(readRelease(bad, r, &error));
    }
    CHECK_FALSE(readRelease(describe("nightly", asset(kFirmwareName, "f") + "," + asset(kPackageName, "p")), r, &error));
    CHECK_FALSE(readRelease(describe("v0.2.0", asset(kFirmwareName, "f")), r, &error));
    CHECK(error == "the release holds no pedal firmware");
    CHECK_FALSE(readRelease(replaced(text, "\"size\":5500", "\"size\":-1"), r, &error));
    CHECK_FALSE(readRelease(replaced(text, "\"size\":5500", "\"size\":99999999999"), r, &error));
    CHECK_FALSE(readRelease(replaced(text, "\"size\":5500", "\"size\":\"5500\""), r, &error));
    CHECK_FALSE(readRelease(replaced(text, kFirmwareUrl, "http://files.example/x"), r, &error));
    CHECK_FALSE(readRelease(replaced(text, "\"sha256:" + sha256Hex(std::string(5500, 'f')) + "\"", "null"), r, &error));
    CHECK(error == "the release's files have no checksum");
    CHECK(r.version == "0.2.0");  // what was read before is left alone
}

TEST_CASE("An update is found, then installed, each when asked") {
    Fixture r("0.2.0");
    Updater u(r.source, r.target, kUrl, "0.1.0");
    CHECK_FALSE(u.run());  // nothing by itself
    CHECK_FALSE(u.requestInstall());
    REQUIRE(u.requestCheck());
    CHECK(u.status().state == State::Checking);
    CHECK_FALSE(u.requestCheck());
    REQUIRE(u.run());
    CHECK(u.status().state == State::Available);
    CHECK(u.status().version == "0.2.0");
    CHECK(r.target.slot[1].empty());

    REQUIRE(u.requestInstall());
    CHECK_FALSE(u.requestInstall());
    REQUIRE(u.run());
    CHECK(u.status().state == State::Installed);
    CHECK(u.status().percent == 100);
    CHECK(r.target.active);
    CHECK(r.target.slot[0] == r.source.files[kPackageUrl]);
    CHECK(r.target.slot[1] == r.source.files[kFirmwareUrl]);
    CHECK_FALSE(u.requestCheck());  // it waits for the restart
}

TEST_CASE("The same or an older release is not offered") {
    for (const char* version : {"0.2.0", "0.1.9"}) {
        Fixture r(version);
        Updater u(r.source, r.target, kUrl, "0.2.0");
        REQUIRE(u.requestCheck());
        u.run();
        CHECK(u.status().state == State::UpToDate);
        CHECK_FALSE(u.requestInstall());
    }
}

TEST_CASE("A failed update never becomes the firmware that starts") {
    Fixture r("0.2.0");
    std::string expected;
    int aborted = 1;
    SUBCASE("damaged file") {
        r.source.files[kFirmwareUrl][4000] = 'x';
        expected = "the downloaded file is damaged";
    }
    SUBCASE("longer file") {
        r.source.files[kFirmwareUrl] += "more";
        expected = "the downloaded file is not the one announced";
    }
    SUBCASE("shorter file") {
        r.source.files[kPackageUrl].pop_back();
        expected = "the downloaded file is damaged";
    }
    SUBCASE("connection lost") {
        r.source.cutFile = kFirmwareUrl;
        expected = "connection lost";
    }
    SUBCASE("flash error") {
        r.target.full = true;
        expected = "flash write failed";
    }
    Updater u(r.source, r.target, kUrl, "0.1.0");
    REQUIRE(u.requestCheck());
    u.run();
    REQUIRE(u.requestInstall());
    u.run();
    CHECK(u.status().state == State::Failed);
    CHECK(u.status().error == expected);
    CHECK_FALSE(r.target.active);
    CHECK(r.target.aborted == aborted);
    CHECK(u.requestCheck());  // it can be tried again
}

TEST_CASE("A check without a usable description, or of an update that does not fit, fails") {
    Fixture r("0.2.0");
    SUBCASE("no release") { r.source.files.clear(); }
    SUBCASE("not JSON") { r.source.files[kUrl] = "<html></html>"; }
    SUBCASE("too long") { r.source.files[kUrl] = std::string(kMaxReleaseBytes + 1, 'x'); }
    SUBCASE("too large for the slot") { r.target.room = 3000; }
    Updater u(r.source, r.target, kUrl, "0.1.0");
    REQUIRE(u.requestCheck());
    u.run();
    CHECK(u.status().state == State::Failed);
    CHECK_FALSE(u.status().error.empty());
    CHECK_FALSE(u.requestInstall());
}

TEST_CASE("A computer's app finds a later release and the address of its own file, and installs nothing") {
    FakeSource source;
    const std::string mac = "JamZero-macos.zip", windows = "JamZero-windows.zip";
    const auto publish = [&](const std::string& tag, const std::string& assets) { source.files[kUrl] = describe(tag, assets); };
    publish("v0.4.0", asset(windows, "w") + "," + asset(mac, std::string(3000, 'm')));

    std::string version, error;
    File file;
    REQUIRE_MESSAGE(readReleaseFile(source.files[kUrl], mac, version, file, &error), error);
    CHECK(version == "0.4.0");
    CHECK(file.url == kFiles + mac);
    CHECK(file.size == 3000);
    CHECK_FALSE(readReleaseFile(source.files[kUrl], "JamZero-linux.zip", version, file, &error));
    CHECK(error == "the release holds no file for this computer");

    AppCheck check(source, kUrl, mac, "0.3.3");
    CHECK(check.status().state == State::Idle);
    CHECK_FALSE(check.run());  // nothing asked
    REQUIRE(check.requestCheck());
    CHECK(check.status().state == State::Checking);
    CHECK_FALSE(check.requestCheck());  // already looking
    CHECK(check.run());
    AppCheck::Status s = check.status();
    CHECK(s.state == State::Available);
    CHECK(s.version == "0.4.0");
    CHECK(s.url == kFiles + mac);

    // The same release, an older one, a release without this computer's file, no answer
    AppCheck same(source, kUrl, mac, "0.4.0");
    REQUIRE(same.requestCheck());
    same.run();
    CHECK(same.status().state == State::UpToDate);
    CHECK(same.status().url.empty());

    publish("v0.5.0", asset(windows, "w"));
    REQUIRE(check.requestCheck());
    check.run();
    s = check.status();
    CHECK(s.state == State::Failed);
    CHECK(s.error == "the release holds no file for this computer");
    CHECK(s.url.empty());

    source.files.clear();
    REQUIRE(check.requestCheck());
    check.run();
    CHECK(check.status().state == State::Failed);
    CHECK(check.status().error == "no update is published");

    source.files[kUrl] = std::string(kMaxReleaseBytes + 1, 'x');
    REQUIRE(check.requestCheck());
    check.run();
    CHECK(check.status().error == "the release's description is too long");
}

TEST_CASE("a preset is downloaded by its code") {
    FakeSource source;
    source.files["https://site.example/api/codes/482913"] = "{\"id\": \"riff\"}";
    source.files["https://site.example/api/codes/000001"] = std::string(kMaxPresetBytes + 1, ' ');
    source.files["https://site.example/api/codes/000002"] = std::string(4000, ' ');
    source.cutFile = "https://site.example/api/codes/000002";
    PresetDownload download(source, "https://site.example/api/codes/");
    using State = PresetDownload::State;

    CHECK_FALSE(download.run());
    for (const char* wrong : {"", "12345", "1234567", "12345a", "../../"}) CHECK_FALSE(download.request(wrong));
    CHECK(download.status().state == State::Idle);

    REQUIRE(download.request("482 913"));
    CHECK_FALSE(download.request("482913"));  // one at a time
    CHECK(download.status().state == State::Downloading);
    CHECK(download.take().empty());
    CHECK(download.run());
    CHECK(download.status().state == State::Ready);
    CHECK(download.take() == "{\"id\": \"riff\"}");
    CHECK(download.status().state == State::Idle);
    CHECK(download.take().empty());

    const std::pair<const char*, const char*> failures[] = {
        {"999999", "this code is wrong or has expired"}, {"000001", "the answer is not a preset"}, {"000002", "connection lost"}};
    for (const auto& [code, reason] : failures) {
        REQUIRE(download.request(code));
        CHECK(download.run());
        CHECK(download.status().state == State::Failed);
        CHECK(download.status().error == reason);
        CHECK(download.take().empty());
    }
}
