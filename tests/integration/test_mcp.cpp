#include <doctest.h>

#include <string>
#include <vector>

#include "control_fixtures.hpp"
#include "jamzero/desktop/mcp.hpp"

using namespace jamzero;
using jamzero::testing::ControlRig;
using json = jamzero::control::Json;
using desktop::HttpReply;
using desktop::HttpRequest;
using desktop::McpService;

namespace {

// A request of the 2025 protocols, which carry their version in a header only
HttpRequest legacy(const std::string& method, json params = json::object()) {
    HttpRequest r;
    r.method = "POST";
    r.path = "/mcp";
    r.headers = {{"host", "127.0.0.1:9002"}, {"mcp-protocol-version", "2025-11-25"}};
    r.body = json{{"jsonrpc", "2.0"}, {"id", 7}, {"method", method}, {"params", std::move(params)}}.dump();
    return r;
}

// A request of the 2026-07-28 protocol
HttpRequest modern(const std::string& method, json params = json::object()) {
    params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}, {"io.modelcontextprotocol/clientCapabilities", json::object()}};
    HttpRequest r = legacy(method, params);
    r.headers["mcp-protocol-version"] = "2026-07-28";
    r.headers["mcp-method"] = method;
    if (params.contains("name")) r.headers["mcp-name"] = params["name"].get<std::string>();
    return r;
}

struct Rig : ControlRig {
    McpService mcp{api, {"1.2.3", ""}};

    json tool(const std::string& name, json arguments = json::object(), bool fails = false) {
        const HttpReply r = mcp.handle(modern("tools/call", {{"name", name}, {"arguments", std::move(arguments)}}), 0.0);
        CAPTURE(name);
        CAPTURE(r.body);
        REQUIRE(r.status == 200);
        const json result = json::parse(r.body)["result"];
        REQUIRE(result["isError"] == fails);
        const std::string text = result["content"][0]["text"].get<std::string>();
        return fails ? json(text) : json::parse(text);
    }
};

int errorCode(const HttpReply& r) { return json::parse(r.body)["error"]["code"].get<int>(); }

// The stage at an address of a state, or null
json at(const json& state, const std::string& address) {
    for (const auto& e : state["chain"]) {
        if (e["effect"] == address) return e;
    }
    return nullptr;
}

// Sends raw bytes to the server and reads until it closes
std::string exchange(uint16_t port, const std::vector<std::string>& parts) {
    REQUIRE(network::startSockets());
    const network::SocketHandle fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    for (const auto& p : parts) {
        network::sendBytes(fd, p.data(), p.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::string out;
    char buf[4096];
    for (;;) {
        pollfd p{fd, POLLIN, 0};
        if (network::pollSockets(&p, 1, 5000) <= 0) break;
        const auto n = network::receiveBytes(fd, buf, sizeof(buf));
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    network::closeSocket(fd);
    return out;
}

}  // namespace

TEST_CASE("both generations of the protocol are spoken") {
    Rig rig;
    const json init = json::parse(rig.mcp.handle(legacy("initialize", {{"protocolVersion", "2025-06-18"}}), 0.0).body)["result"];
    CHECK(init["protocolVersion"] == "2025-06-18");
    CHECK(init["serverInfo"]["name"] == "jamzero");
    CHECK(init["capabilities"].contains("tools"));
    CHECK(json::parse(rig.mcp.handle(legacy("initialize", {{"protocolVersion", "1999-01-01"}}), 0.0).body)["result"]["protocolVersion"] == "2025-11-25");
    CHECK(json::parse(rig.mcp.handle(legacy("ping"), 0.0).body)["result"] == json::object());
    const json old = json::parse(rig.mcp.handle(legacy("tools/list"), 0.0).body)["result"];
    CHECK(old["tools"].size() == 14);
    CHECK_FALSE(old.contains("resultType"));

    const json discover = json::parse(rig.mcp.handle(modern("server/discover"), 0.0).body)["result"];
    CHECK(discover["resultType"] == "complete");
    CHECK(discover["supportedVersions"][0] == "2026-07-28");
    CHECK(discover["_meta"]["io.modelcontextprotocol/serverInfo"]["version"] == "1.2.3");
    const json list = json::parse(rig.mcp.handle(modern("tools/list"), 0.0).body)["result"];
    CHECK(list["tools"] == old["tools"]);
    CHECK(list.contains("ttlMs"));

    HttpRequest note = legacy("notifications/initialized");
    note.body = R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
    CHECK(rig.mcp.handle(note, 0.0).status == 202);
}

TEST_CASE("malformed requests, unknown versions and headers that differ from the body are refused") {
    Rig rig;
    HttpRequest r = modern("tools/list");
    r.headers["mcp-protocol-version"] = "2025-11-25";
    CHECK(rig.mcp.handle(r, 0.0).status == 400);
    CHECK(errorCode(rig.mcp.handle(r, 0.0)) == -32020);
    r = modern("tools/list");
    r.headers.erase("mcp-method");
    CHECK(errorCode(rig.mcp.handle(r, 0.0)) == -32020);
    r = modern("tools/call", {{"name", "get_state"}});
    r.headers["mcp-name"] = "list_presets";
    CHECK(errorCode(rig.mcp.handle(r, 0.0)) == -32020);
    r.headers["mcp-name"] = "=?base64?Z2V0X3N0YXRl?=";  // get_state
    CHECK(rig.mcp.handle(r, 0.0).status == 200);
    r = legacy("tools/list");
    r.headers["mcp-protocol-version"] = "2030-01-01";
    CHECK(rig.mcp.handle(r, 0.0).status == 400);
    CHECK(errorCode(rig.mcp.handle(r, 0.0)) == -32022);
    r.headers["mcp-protocol-version"] = "2026-07-28";  // without its _meta
    CHECK(errorCode(rig.mcp.handle(r, 0.0)) == -32602);
    CHECK(rig.mcp.handle(modern("resources/list"), 0.0).status == 404);
    CHECK(errorCode(rig.mcp.handle(modern("resources/list"), 0.0)) == -32601);
    CHECK(errorCode(rig.mcp.handle(modern("tools/call", {{"name", "format_disk"}}), 0.0)) == -32602);
    for (const char* body : {"", "{", "[]", "3", "null", R"({"jsonrpc":"2.0"})", R"({"jsonrpc":"2.0","id":null,"method":"ping"})",
                             R"({"jsonrpc":"2.0","id":1,"method":4})", R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":[]})",
                             R"({"jsonrpc":"2.0","id":1,"method":"tools/list","params":{"_meta":3},"x":1})"}) {
        CAPTURE(body);
        r = legacy("ping");
        r.body = body;
        CHECK_NOTHROW(rig.mcp.handle(r, 0.0));
    }
    r = legacy("ping");
    r.method = "GET";
    CHECK(rig.mcp.handle(r, 0.0).status == 405);
    r.path = "/";
    CHECK(rig.mcp.handle(r, 0.0).status == 404);
}

TEST_CASE("a web page from elsewhere is refused, and a password is asked for when there is one") {
    Rig rig;
    HttpRequest r = legacy("tools/list");
    for (const char* origin : {"https://evil.example", "null", "http://localhost.evil.example", "http://127.0.0.1.evil.example:9002", "file://"}) {
        CAPTURE(origin);
        r.headers["origin"] = origin;
        CHECK(rig.mcp.handle(r, 0.0).status == 403);
    }
    r.headers["origin"] = "http://localhost:6274";
    CHECK(rig.mcp.handle(r, 0.0).status == 200);
    r.headers["host"] = "evil.example:9002";  // a name that was made to point here
    CHECK(rig.mcp.handle(r, 0.0).status == 403);

    McpService locked(rig.api, {"1", "secret"});
    r = legacy("tools/list");
    CHECK(locked.handle(r, 0.0).status == 401);
    r.headers["authorization"] = "Bearer secret";
    CHECK(locked.handle(r, 0.0).status == 200);
    r.headers["authorization"] = "Bearer wrong";
    for (int i = 0; i < 5; ++i) CHECK(locked.handle(r, 1.0).status == 401);
    r.headers["authorization"] = "Bearer secret";
    CHECK(locked.handle(r, 2.0).status == 429);
    CHECK(locked.handle(r, 20.0).status == 200);
}

TEST_CASE("an assistant finds an effect by what inspired it and builds a sound with it") {
    Rig rig;
    const json effects = rig.tool("list_effects")["effects"];
    std::string fuzz;
    for (const auto& e : effects) {
        if (e.value("inspired_by", "") == "Electro-Harmonix Big Muff Pi") fuzz = e["type"].get<std::string>();
        CHECK_FALSE(e["description"].get<std::string>().empty());
    }
    REQUIRE(fuzz == "big_fuzz");
    CHECK(rig.tool("list_effects", {{"category", "reverb"}})["effects"].size() == 3);
    const json described = rig.tool("describe_effect", {{"type", fuzz}});
    CHECK(described["params"][0]["key"] == "sustain");
    CHECK(described["params"][0]["default"] == 6.0);
    CHECK(rig.tool("describe_effect", {{"type", "amp"}})["params"].size() == 20);

    json state = rig.tool("add_effect", {{"type", fuzz}, {"place", "before_amp"}, {"params", {{"sustain", 7.5}}}});
    const std::string address = state["added"].get<std::string>();
    CHECK(state["unsaved_changes"] == true);
    CHECK(at(state, address)["params"]["sustain"] == 7.5);
    state = rig.tool("add_effect", {{"type", "delay_single"}, {"place", "after_amp"}, {"params", {{"note", "1/8 dotted"}, {"mix", 500}}}});
    const std::string delay = state["added"].get<std::string>();
    CHECK(at(state, delay)["params"]["note"] == "1/8 dotted");
    CHECK(at(state, delay)["params"]["mix"] == 100.0);  // limited to its range
    CHECK(rig.tool("set_params", {{"effect", delay}, {"params", {{"feedback", 20}, {"note", 0}}}})["params"]["note"] == "Off");
    CHECK(rig.tool("set_effect_enabled", {{"effect", delay}, {"enabled", false}})["enabled"] == false);

    // One wrong parameter: none of them is set
    const json why = rig.tool("set_params", {{"effect", address}, {"params", {{"sustain", 1}, {"warmth", 3}}}}, true);
    CHECK(why.get<std::string>().find("sustain, tone, volume") != std::string::npos);
    CHECK(at(rig.tool("get_state"), address)["params"]["sustain"] == 7.5);

    CHECK(at(rig.tool("remove_effect", {{"effect", delay}}), delay).is_null());
    const json moved = rig.tool("move_effect", {{"effect", address}, {"direction", "later"}});
    CHECK(at(moved, address).is_null());  // across the amp
    CHECK(moved["chain"].dump().find(fuzz) != std::string::npos);
}

TEST_CASE("unsaved changes are not lost by accident, and saving makes a new preset") {
    Rig rig;
    const json presets = rig.tool("list_presets")["presets"];
    REQUIRE(presets.size() >= 2);
    const std::string other = presets[1]["id"].get<std::string>();
    CHECK(rig.tool("select_preset", {{"id", other}})["preset"]["id"] == other);
    rig.tool("set_params", {{"effect", "output"}, {"params", {{"level", -12}}}});
    CHECK(rig.tool("select_preset", {{"id", presets[0]["id"]}}, true).get<std::string>().find("unsaved") != std::string::npos);
    const json saved = rig.tool("save_preset_as", {{"name", "Made by an assistant"}});
    CHECK(saved["preset"]["name"] == "Made by an assistant");
    CHECK(saved["unsaved_changes"] == false);
    CHECK(rig.tool("list_presets")["presets"].size() == presets.size() + 1);
    CHECK(at(saved, "output")["params"]["level"] == -12.0);
    rig.tool("set_params", {{"effect", "output"}, {"params", {{"level", -20}}}});
    CHECK(at(rig.tool("select_preset", {{"id", saved["preset"]["id"]}, {"discard_changes", true}}), "output")["params"]["level"] == -12.0);
}

TEST_CASE("wrong arguments of any type get an answer") {
    Rig rig;
    const json tools = json::parse(rig.mcp.handle(legacy("tools/list"), 0.0).body)["result"]["tools"];
    const json values[] = {nullptr, true, -1, 1e300, "x", "", "pre.1", "../../etc/passwd", json::array({1}), json::object({{"k", json::array()}})};
    for (const auto& t : tools) {
        if (!t["inputSchema"].contains("properties")) continue;
        for (const json& v : values) {
            json arguments = json::object();
            for (auto p = t["inputSchema"]["properties"].begin(); p != t["inputSchema"]["properties"].end(); ++p) arguments[p.key()] = v;
            HttpReply r;
            CHECK_NOTHROW(r = rig.mcp.handle(legacy("tools/call", {{"name", t["name"]}, {"arguments", arguments}}), 0.0));
            CHECK(r.status == 200);
        }
    }
    rig.tool("get_state", {{"extra", 1}}, true);
}

TEST_CASE("the server answers over HTTP on the loopback") {
    Rig rig;
    desktop::McpServer server(rig.api, {"1", ""});
    std::string error;
    REQUIRE_MESSAGE(server.start(0, &error), error);
    CHECK(server.url() == "http://127.0.0.1:" + std::to_string(server.port()) + "/mcp");
    const std::string body = R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})";
    const std::string head = "POST /mcp HTTP/1.1\r\nHOST: localhost:1\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    // In one piece, and cut in the middle of a header and of the body
    for (const auto& parts : {std::vector<std::string>{head + body}, {head.substr(0, 30), head.substr(30) + body.substr(0, 9), body.substr(9)}}) {
        const std::string reply = exchange(server.port(), parts);
        CHECK(reply.compare(0, 15, "HTTP/1.1 200 OK") == 0);
        const size_t at = reply.find("\r\n\r\n");
        REQUIRE(at != std::string::npos);
        CHECK(json::parse(reply.substr(at + 4))["id"] == "a");
    }
    const auto status = [&](const std::string& request) { return exchange(server.port(), {request}).substr(9, 3); };
    CHECK(status("GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n") == "405");
    CHECK(status("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n") == "411");
    CHECK(status("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 99999999\r\n\r\n") == "413");
    CHECK(status("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: -4\r\n\r\n") == "413");
    CHECK(status("nonsense\r\n\r\n") == "400");
    CHECK(status(std::string(20000, 'x')) == "431");
    // A second server cannot take the port
    desktop::McpServer second(rig.api, {"1", ""});
    CHECK_FALSE(second.start(server.port(), &error));
}
