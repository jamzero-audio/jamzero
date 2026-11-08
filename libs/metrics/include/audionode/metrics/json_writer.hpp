#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace audionode::metrics {

// Minimal streaming JSON writer used for reports and traces
class JsonWriter {
public:
    JsonWriter& beginObject();
    JsonWriter& endObject();
    JsonWriter& beginArray();
    JsonWriter& endArray();
    JsonWriter& key(std::string_view name);
    JsonWriter& value(std::string_view text);
    JsonWriter& value(const char* text) { return value(std::string_view(text)); }
    JsonWriter& value(double number);
    JsonWriter& value(uint64_t number);
    JsonWriter& value(int64_t number);
    JsonWriter& value(uint32_t number) { return value(static_cast<uint64_t>(number)); }
    JsonWriter& value(int number) { return value(static_cast<int64_t>(number)); }
    JsonWriter& value(bool flag);

    const std::string& str() const { return out_; }

private:
    void beforeValue();

    std::string out_;
    std::vector<bool> firstInScope_{true};
    bool afterKey_ = false;
};

// Escapes a string for use inside a JSON document
std::string jsonEscape(std::string_view text);

}  // namespace audionode::metrics
