#pragma once
#include <ArduinoJson.h>

#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

#include "color.h"
#include "model.h"

struct HueError : std::runtime_error {
    explicit HueError(const String& message) : std::runtime_error(message.c_str()) {}
};

struct Channel {
    String lamp;
    int segment = 0;
};

// The bridge certificate names the bridge id and is often self-signed,
// so its fingerprint is remembered on first contact and compared afterwards.
class Bridge {
public:
    String ip, fingerprint, key, clientKey;

    bool pair();
    std::vector<Lamp> lamps();
    void identify(const String& device);
    void switchArea(const String& area, const char* action);
    String saveArea(const String& area, const std::map<String, Placement>& placed, const std::vector<Lamp>& lamps);
    std::map<uint8_t, Channel> channels(const String& area);
    String pskIdentity();

private:
    JsonDocument call(const char* method, const String& path, const JsonDocument* body = nullptr,
                      const JsonDocument* filter = nullptr, String* applicationId = nullptr);
    JsonDocument get(const char* kind, const char* filterJson);
};

class HueStream {
public:
    HueStream(const Bridge& bridge, const String& area, const String& identity);
    ~HueStream();
    HueStream(const HueStream&) = delete;
    HueStream& operator=(const HueStream&) = delete;

    // Returns false when the bridge closed the connection.
    bool send(const std::map<uint8_t, color::Rgb>& colors);

private:
    struct Tls;
    void close();
    Bridge bridge_;
    String area_;
    uint8_t sequence_ = 0;
    std::unique_ptr<Tls> tls_;
};
