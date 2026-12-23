// The node in a web page or in Node.js: the same NodeHost, NodeController and control protocol as the pedal, in a standalone
// WebAssembly module (no Emscripten JavaScript, a few WASI imports the TypeScript package provides). One thread: the caller
// (an AudioWorklet, or a script rendering offline) runs the audio, the commands and the service in turn. No network.

#include <emscripten/emscripten.h>

#include "web_node.hpp"

using jamzero::web::WebNode;

// C interface for the TypeScript package. Strings in are NUL-terminated UTF-8 the caller allocated with malloc; strings
// and bytes out stay owned by the node until its next call that returns one (jz_result_size gives their length).
extern "C" {

// A new node with an empty package
EMSCRIPTEN_KEEPALIVE WebNode* jz_create() {
    try {
        return new WebNode();
    } catch (...) {
        return nullptr;
    }
}

EMSCRIPTEN_KEEPALIVE void jz_destroy(WebNode* node) { delete node; }

// Adds or replaces a package file (before jz_start, or later followed by library.rescan)
EMSCRIPTEN_KEEPALIVE int jz_add_file(WebNode* node, const char* path, const uint8_t* data, uint32_t size) {
    if (!node || !path) return 0;
    try {
        node->files->add(path, std::vector<uint8_t>(data, data + size));
        return 1;
    } catch (...) {
        return 0;
    }
}

// Removes a package file; 1 when it was there
EMSCRIPTEN_KEEPALIVE int jz_remove_file(WebNode* node, const char* path) {
    return node && path && node->files->remove(std::string(path)) ? 1 : 0;
}

// Imports the package (validation, models, the active preset); 0 on failure, the reason in jz_error
EMSCRIPTEN_KEEPALIVE int jz_start(WebNode* node) {
    if (!node || node->controller) return 0;
    try {
        return node->start() ? 1 : 0;
    } catch (const std::exception& e) {
        node->error = e.what();
    } catch (...) {
        node->error = "unknown error";
    }
    return 0;
}

EMSCRIPTEN_KEEPALIVE const char* jz_error(WebNode* node) { return node ? node->error.c_str() : ""; }
EMSCRIPTEN_KEEPALIVE uint32_t jz_sample_rate(WebNode* node) { return node ? node->sampleRate : 0; }
EMSCRIPTEN_KEEPALIVE uint32_t jz_block_frames(WebNode* node) { return node ? node->blockFrames : 0; }
EMSCRIPTEN_KEEPALIVE uint32_t jz_max_frames() { return jamzero::web::kMaxFrames; }
EMSCRIPTEN_KEEPALIVE float* jz_input(WebNode* node) { return node ? node->in.data() : nullptr; }
EMSCRIPTEN_KEEPALIVE float* jz_output_left(WebNode* node) { return node ? node->outLeft.data() : nullptr; }
EMSCRIPTEN_KEEPALIVE float* jz_output_right(WebNode* node) { return node ? node->outRight.data() : nullptr; }

// Runs `frames` frames (a multiple of the block, at most jz_max_frames) from jz_input into jz_output_left/right; 0 if refused
EMSCRIPTEN_KEEPALIVE int jz_process(WebNode* node, uint32_t frames) {
    if (!node || !node->host || frames > jamzero::web::kMaxFrames || frames % node->blockFrames != 0) return 0;
    for (uint32_t done = 0; done < frames; done += node->blockFrames) {
        node->input.set(node->in.data() + done);
        node->output.set(node->outLeft.data() + done, node->outRight.data() + done);
        node->host->processAudioBlock();
    }
    node->input.set(nullptr);
    node->output.set(nullptr, nullptr);
    return 1;
}

// The track player, the tuner and the release of old graphs: call every few milliseconds of audio
EMSCRIPTEN_KEEPALIVE void jz_service(WebNode* node) {
    if (!node || !node->controller) return;
    try {
        node->controller->service();
        if (++node->serviceCalls % 20 == 0) node->host->collectRetired();
    } catch (...) {
    }
}

// Hands JSON-RPC lines (newline-separated) to the control session; returns the answers, one per line
EMSCRIPTEN_KEEPALIVE const char* jz_request(WebNode* node, const char* lines) {
    if (!node) return "";
    node->text.clear();
    if (!node->session || !lines) return node->text.c_str();
    try {
        std::vector<std::string> in, out;
        std::string all(lines);
        if (all.empty() || all.back() != '\n') all += '\n';
        if (!node->reader.feed(all.data(), all.size(), in)) return node->text.c_str();
        node->session->handle(in, out, node->clock.seconds());
        for (const auto& line : out) {
            node->text += line;
            node->text += '\n';
        }
    } catch (...) {
    }
    return node->text.c_str();
}

// The notifications due now for the topics subscribed to, one per line
EMSCRIPTEN_KEEPALIVE const char* jz_poll(WebNode* node) {
    if (!node) return "";
    node->text.clear();
    if (!node->session) return node->text.c_str();
    try {
        std::vector<std::string> out;
        node->session->poll(out, node->clock.seconds());
        for (const auto& line : out) {
            node->text += line;
            node->text += '\n';
        }
    } catch (...) {
    }
    return node->text.c_str();
}

}  // extern "C"

namespace {

// Hands a preset file's text to `use`; 0 on failure, the reason in jz_error
template <typename Use>
int withPreset(WebNode* node, const char* json, Use use) {
    if (!node || !node->controller || !json) return 0;
    try {
        jamzero::config::PresetDoc doc;
        node->error.clear();
        return jamzero::config::parsePreset(json, jamzero::config::PackageLimits{}, doc, &node->error) && use(doc) ? 1 : 0;
    } catch (const std::exception& e) {
        node->error = e.what();
    } catch (...) {
        node->error = "unknown error";
    }
    return 0;
}

}  // namespace

extern "C" {

// Adds a preset file's text to the package (its model and cabinet are files of it) and chooses it; on failure the sound stays
EMSCRIPTEN_KEEPALIVE int jz_load_preset(WebNode* node, const char* json) {
    return withPreset(node, json, [&](const jamzero::config::PresetDoc& doc) {
        if (!node->controller->openPreset(doc, &node->error)) return false;
        const std::string text(json);
        node->files->add("presets/" + doc.id + ".json", std::vector<uint8_t>(text.begin(), text.end()));  // a rescan finds it
        return true;
    });
}

// Puts unsaved edits (jz_export_preset of another node) back on the active preset
EMSCRIPTEN_KEEPALIVE int jz_restore_edits(WebNode* node, const char* json) {
    return withPreset(node, json, [&](const jamzero::config::PresetDoc& doc) { return node->controller->restoreEditedPreset(doc, &node->error); });
}

// The preset as edited now (unsaved changes included) in the preset file format; empty without a guitar chain
EMSCRIPTEN_KEEPALIVE const char* jz_export_preset(WebNode* node) {
    if (!node) return "";
    node->text.clear();
    try {
        jamzero::config::PresetDoc doc;
        if (node->controller && node->controller->editedPreset(doc)) node->text = jamzero::config::serializePreset(doc);
    } catch (...) {
        node->text.clear();
    }
    return node->text.c_str();
}

// Every file of the package as a JSON array of {"path", "size"} (saved presets and recordings included)
EMSCRIPTEN_KEEPALIVE const char* jz_list_files(WebNode* node) {
    if (!node) return "[]";
    try {
        jamzero::Json list = jamzero::Json::array();
        for (const auto& path : node->files->paths()) {
            const auto* data = node->files->find(path);
            list.push_back({{"path", path}, {"size", data ? data->size() : 0}});
        }
        node->text = list.dump();
    } catch (...) {
        node->text = "[]";
    }
    return node->text.c_str();
}

// A package file's bytes (size in jz_result_size); null when it does not exist
EMSCRIPTEN_KEEPALIVE const uint8_t* jz_read_file(WebNode* node, const char* path) {
    if (!node || !path) return nullptr;
    const auto* data = node->files->find(path);
    if (!data) return nullptr;
    node->bytes = *data;
    return node->bytes.data();
}

// Length in bytes of the last string or file returned
EMSCRIPTEN_KEEPALIVE uint32_t jz_result_size(WebNode* node, int file) {
    if (!node) return 0;
    return static_cast<uint32_t>(file ? node->bytes.size() : node->text.size());
}

}  // extern "C"
