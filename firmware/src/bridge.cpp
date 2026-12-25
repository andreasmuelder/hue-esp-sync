#include "bridge.h"

#include <WiFiClientSecure.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>

#include <algorithm>

namespace {
constexpr const char* kAreaName = "TV Ambilight";
constexpr const char* kAreaPath = "/clip/v2/resource/entertainment_configuration";
std::recursive_mutex requestLock;  // one TLS session at a time, each needs about 40 KB

String hex(const uint8_t* bytes, size_t length) {
    String out;
    char part[3];
    for (size_t i = 0; i < length; i++) {
        snprintf(part, sizeof part, "%02x", bytes[i]);
        out += part;
    }
    return out;
}

String peerFingerprint(WiFiClientSecure& client) {
    const mbedtls_x509_crt* cert = client.getPeerCertificate();
    if (!cert) return "";
    uint8_t digest[32];
    mbedtls_sha256_ret(cert->raw.p, cert->raw.len, digest, 0);
    return hex(digest, sizeof digest);
}

float limit(float v) { return std::max(-1.0f, std::min(1.0f, v)); }
}  // namespace

JsonDocument Bridge::call(const char* method, const String& path, const JsonDocument* body,
                          const JsonDocument* filter, String* applicationId) {
    std::lock_guard<std::recursive_mutex> guard(requestLock);
    WiFiClientSecure client;
    client.setInsecure();
    client.setHandshakeTimeout(8);
    if (!client.connect(ip.c_str(), 443, 5000)) throw HueError("Bridge " + ip + " ist nicht erreichbar.");
    client.setTimeout(8);
    const String seen = peerFingerprint(client);
    if (fingerprint.isEmpty()) fingerprint = seen;
    if (seen.isEmpty() || seen != fingerprint)
        throw HueError("Das Zertifikat der Bridge hat sich geändert. Bitte neu koppeln.");

    String payload;
    if (body) serializeJson(*body, payload);
    String request = String(method) + " " + path + " HTTP/1.0\r\nHost: " + ip + "\r\nConnection: close\r\n";
    if (!key.isEmpty()) request += "hue-application-key: " + key + "\r\n";
    if (body) request += "Content-Type: application/json\r\nContent-Length: " + String(payload.length()) + "\r\n";
    client.print(request + "\r\n" + payload);

    const String statusLine = client.readStringUntil('\n');
    const int status = statusLine.substring(statusLine.indexOf(' ') + 1).toInt();
    if (status == 0) throw HueError("Die Bridge antwortet nicht.");
    while (true) {
        String line = client.readStringUntil('\n');
        line.trim();
        if (line.isEmpty()) break;
        const int colon = line.indexOf(':');
        String name = line.substring(0, colon);
        name.toLowerCase();
        if (applicationId && name == "hue-application-id") {
            *applicationId = line.substring(colon + 1);
            applicationId->trim();
        }
    }
    JsonDocument answer;
    if (status >= 300) {
        deserializeJson(answer, client);
        const char* reason = answer["errors"][0]["description"] | "";
        throw HueError("Bridge meldet Fehler " + String(status) + ": " + reason);
    }
    const auto nesting = DeserializationOption::NestingLimit(20);
    const auto error = filter ? deserializeJson(answer, client, DeserializationOption::Filter(*filter), nesting)
                              : deserializeJson(answer, client, nesting);
    if (error && error != DeserializationError::EmptyInput)
        throw HueError(String("Antwort der Bridge ist unvollständig: ") + error.c_str());
    return answer;
}

JsonDocument Bridge::get(const char* kind, const char* filterJson) {
    JsonDocument filter;
    deserializeJson(filter["data"][0], filterJson);
    return call("GET", String("/clip/v2/resource/") + kind, nullptr, &filter);
}

bool Bridge::pair() {
    JsonDocument body;
    body["devicetype"] = "hue_ambilight#esp32";
    body["generateclientkey"] = true;
    const JsonDocument answer = call("POST", "/api", &body);
    JsonObjectConst item = answer[0];
    if (item["success"].is<JsonObjectConst>()) {
        key = item["success"]["username"] | "";
        clientKey = item["success"]["clientkey"] | "";
        return true;
    }
    if (item["error"]["type"] == 101) return false;
    throw HueError(String("Koppeln fehlgeschlagen: ") + (item["error"]["description"] | "unbekannt"));
}

std::vector<Lamp> Bridge::lamps() {
    std::map<String, bool> lights;
    std::map<String, int> renderers;
    std::map<String, String> rooms;
    {
        const JsonDocument doc = get("light", R"({"id":true,"color":{"gamut_type":true}})");
        for (JsonObjectConst x : doc["data"].as<JsonArrayConst>())
            lights[x["id"].as<String>()] = x["color"].is<JsonObjectConst>();
    }
    {
        const JsonDocument doc = get("entertainment", R"({"id":true,"renderer":true,"segments":{"max_segments":true}})");
        for (JsonObjectConst x : doc["data"].as<JsonArrayConst>())
            if (x["renderer"] | false) renderers[x["id"].as<String>()] = x["segments"]["max_segments"] | 1;
    }
    {
        const JsonDocument doc = get("room", R"({"metadata":{"name":true},"children":[{"rid":true}]})");
        for (JsonObjectConst x : doc["data"].as<JsonArrayConst>())
            for (JsonObjectConst c : x["children"].as<JsonArrayConst>())
                rooms[c["rid"].as<String>()] = x["metadata"]["name"].as<String>();
    }
    std::vector<Lamp> result;
    const JsonDocument doc = get("device",
        R"({"id":true,"metadata":{"name":true},"product_data":{"product_name":true},"services":[{"rid":true}]})");
    for (JsonObjectConst x : doc["data"].as<JsonArrayConst>()) {
        Lamp lamp;
        bool isLight = false;
        lamp.id = lamp.device = x["id"].as<String>();
        for (JsonObjectConst s : x["services"].as<JsonArrayConst>()) {
            const String rid = s["rid"].as<String>();
            if (const auto light = lights.find(rid); light != lights.end()) {
                isLight = true;
                lamp.color = lamp.color || light->second;
            }
            if (const auto renderer = renderers.find(rid); renderer != renderers.end() && !lamp.sync) {
                lamp.sync = true;
                lamp.id = rid;
                lamp.segments = renderer->second;
            }
        }
        if (!isLight) continue;
        lamp.name = x["metadata"]["name"].as<String>();
        lamp.product = x["product_data"]["product_name"] | "";
        const auto room = rooms.find(lamp.device);
        lamp.room = room == rooms.end() ? String("Ohne Raum") : room->second;
        result.push_back(lamp);
    }
    std::sort(result.begin(), result.end(), [](const Lamp& a, const Lamp& b) {
        const int byRoom = strcasecmp(a.room.c_str(), b.room.c_str());
        return byRoom ? byRoom < 0 : strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return result;
}

void Bridge::identify(const String& device) {
    JsonDocument body;
    body["identify"]["action"] = "identify";
    call("PUT", "/clip/v2/resource/device/" + device, &body);
}

void Bridge::switchArea(const String& area, const char* action) {
    JsonDocument body;
    body["action"] = action;
    call("PUT", String(kAreaPath) + "/" + area, &body);
}

String Bridge::saveArea(const String& area, const std::map<String, Placement>& placed, const std::vector<Lamp>& lamps) {
    bool exists = false;
    {
        const JsonDocument doc = get("entertainment_configuration", R"({"id":true})");
        for (JsonObjectConst a : doc["data"].as<JsonArrayConst>()) exists = exists || a["id"] == area;
    }
    for (const bool twoEnds : {true, false}) {  // some light strips want two end points, others only one
        JsonDocument body;
        if (!exists) {
            body["type"] = "entertainment_configuration";
            body["metadata"]["name"] = kAreaName;
            body["configuration_type"] = "screen";
            body["stream_proxy"]["mode"] = "auto";
        }
        JsonArray locations = body["locations"]["service_locations"].to<JsonArray>();
        for (const auto& [id, p] : placed) {
            const auto lamp = std::find_if(lamps.begin(), lamps.end(), [&id = id](const Lamp& l) { return l.id == id; });
            const float x = limit(p.x);
            std::vector<float> spots{x};
            if (twoEnds && lamp != lamps.end() && lamp->segments > 1)
                spots = {limit(x - p.spread), limit(x + p.spread)};
            JsonObject location = locations.add<JsonObject>();
            location["service"]["rid"] = id;
            location["service"]["rtype"] = "entertainment";
            for (const float spot : spots) {
                JsonObject position = location["positions"].add<JsonObject>();
                position["x"] = spot;
                position["y"] = 0.8;
                position["z"] = limit(p.z);
            }
        }
        try {
            if (exists) {
                call("PUT", String(kAreaPath) + "/" + area, &body);
                return area;
            }
            return call("POST", kAreaPath, &body)["data"][0]["rid"].as<String>();
        } catch (const HueError&) {
            if (!twoEnds) throw;
        }
    }
    return area;
}

std::map<uint8_t, Channel> Bridge::channels(const String& area) {
    const JsonDocument doc = get("entertainment_configuration",
        R"({"id":true,"channels":[{"channel_id":true,"members":[{"index":true,"service":{"rid":true}}]}]})");
    for (JsonObjectConst a : doc["data"].as<JsonArrayConst>()) {
        if (a["id"] != area) continue;
        std::map<uint8_t, Channel> result;
        for (JsonObjectConst c : a["channels"].as<JsonArrayConst>()) {
            JsonObjectConst member = c["members"][0];
            if (!member.isNull())
                result[c["channel_id"].as<uint8_t>()] = {member["service"]["rid"].as<String>(), member["index"] | 0};
        }
        return result;
    }
    return {};
}

String Bridge::pskIdentity() {
    String id;
    try {
        call("GET", "/auth/v1", nullptr, nullptr, &id);
    } catch (const HueError&) {
    }
    return id.isEmpty() ? key : id;
}

struct HueStream::Tls {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context random;
    int ciphers[2] = {MBEDTLS_TLS_PSK_WITH_AES_128_GCM_SHA256, 0};
    uint32_t timerStart = 0, timerMiddle = 0, timerEnd = 0;

    Tls() {
        mbedtls_net_init(&net);
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&config);
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&random);
    }
    ~Tls() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
        mbedtls_ctr_drbg_free(&random);
        mbedtls_entropy_free(&entropy);
        mbedtls_net_free(&net);
    }
    static void setTimer(void* self, uint32_t middle, uint32_t end) {
        auto* t = static_cast<Tls*>(self);
        t->timerStart = millis();
        t->timerMiddle = middle;
        t->timerEnd = end;
    }
    static int getTimer(void* self) {
        const auto* t = static_cast<Tls*>(self);
        if (t->timerEnd == 0) return -1;
        const uint32_t elapsed = millis() - t->timerStart;
        return elapsed >= t->timerEnd ? 2 : elapsed >= t->timerMiddle ? 1 : 0;
    }
};

HueStream::HueStream(const Bridge& bridge, const String& area, const String& identity)
    : bridge_(bridge), area_(area), tls_(new Tls) {
    std::vector<uint8_t> psk;
    for (size_t i = 0; i + 1 < bridge.clientKey.length(); i += 2)
        psk.push_back(strtol(bridge.clientKey.substring(i, i + 2).c_str(), nullptr, 16));
    bridge_.switchArea(area_, "start");

    Tls& t = *tls_;
    int rc = mbedtls_ctr_drbg_seed(&t.random, mbedtls_entropy_func, &t.entropy, nullptr, 0);
    if (!rc) rc = mbedtls_ssl_config_defaults(&t.config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                              MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_rng(&t.config, mbedtls_ctr_drbg_random, &t.random);
    mbedtls_ssl_conf_ciphersuites(&t.config, t.ciphers);
    mbedtls_ssl_conf_handshake_timeout(&t.config, 400, 3200);
    if (!rc) rc = mbedtls_ssl_conf_psk(&t.config, psk.data(), psk.size(),
                                       reinterpret_cast<const uint8_t*>(identity.c_str()), identity.length());
    if (!rc) rc = mbedtls_ssl_setup(&t.ssl, &t.config);
    if (!rc) rc = mbedtls_net_connect(&t.net, bridge.ip.c_str(), "2100", MBEDTLS_NET_PROTO_UDP);
    if (!rc) rc = mbedtls_net_set_nonblock(&t.net);
    if (!rc) {
        mbedtls_ssl_set_bio(&t.ssl, &t.net, mbedtls_net_send, mbedtls_net_recv, nullptr);
        mbedtls_ssl_set_timer_cb(&t.ssl, &t, Tls::setTimer, Tls::getTimer);
        const uint32_t begin = millis();
        do {
            rc = mbedtls_ssl_handshake(&t.ssl);
            if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) delay(5);
        } while ((rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) && millis() - begin < 10000);
    }
    if (rc) {
        close();
        char code[12];
        snprintf(code, sizeof code, "-0x%04x", unsigned(-rc));
        throw HueError(String("Farbverbindung zur Bridge fehlgeschlagen (") + code + ").");
    }
}

HueStream::~HueStream() {
    if (tls_) mbedtls_ssl_close_notify(&tls_->ssl);
    close();
}

void HueStream::close() {
    tls_.reset();
    try {
        bridge_.switchArea(area_, "stop");
    } catch (const HueError& e) {
        Serial.printf("Could not stop the area: %s\n", e.what());
    }
}

bool HueStream::send(const std::map<uint8_t, color::Rgb>& colors) {
    constexpr uint8_t kColorSpaceXy = 1;
    std::vector<uint8_t> message{'H', 'u', 'e', 'S', 't', 'r', 'e', 'a', 'm', 2, 0, sequence_++, 0, 0, kColorSpaceXy, 0};
    message.insert(message.end(), area_.begin(), area_.end());
    for (const auto& [channel, rgb] : colors) {
        message.push_back(channel);
        for (const float v : color::toXyBrightness(rgb)) {
            const uint16_t raw = std::lround(std::max(0.0f, std::min(1.0f, v)) * 65535);
            message.push_back(raw >> 8);
            message.push_back(raw & 0xff);
        }
    }
    const int sent = mbedtls_ssl_write(&tls_->ssl, message.data(), message.size());
    if (sent < 0 && sent != MBEDTLS_ERR_SSL_WANT_READ && sent != MBEDTLS_ERR_SSL_WANT_WRITE) return false;
    uint8_t ignored[64];
    const int received = mbedtls_ssl_read(&tls_->ssl, ignored, sizeof ignored);
    return received > 0 || received == MBEDTLS_ERR_SSL_WANT_READ || received == MBEDTLS_ERR_SSL_WANT_WRITE;
}
