#include "ambilight.h"

#include <ESPmDNS.h>
#include <lwip/sockets.h>

#include <algorithm>

namespace {
constexpr uint16_t kUdpPort = 21324;
constexpr uint32_t kFrameMs = 20, kNoDataMs = 5000, kAllBlackMs = 60000, kSaveDelayMs = 2000;
constexpr size_t kMaxLeds = 490;
constexpr uint8_t kDrgb = 2;

using Guard = std::lock_guard<std::recursive_mutex>;

float clampTo(float v, float low, float high) { return std::isfinite(v) ? std::max(low, std::min(high, v)) : low; }

void update(JsonObjectConst body, const char* key, float& target, float low, float high) {
    if (body[key].is<float>()) target = clampTo(body[key].as<float>(), low, high);
}

String text(const JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    return out;
}

const String kOk = "{\"ok\":true}";
}  // namespace

void Ambilight::begin() {
    data_ = loadData();
    socket_ = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kUdpPort);
    address.sin_addr.s_addr = INADDR_ANY;
    if (bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0)
        Serial.println("Could not open the UDP port");
    fcntl(socket_, F_SETFL, O_NONBLOCK);
    xTaskCreatePinnedToCore(taskEntry, "ambilight", 16384, this, 2, nullptr, 1);
}

void Ambilight::changed() {
    changedAt_ = millis() | 1;
    retryNow_ = true;
}

void Ambilight::persistIfNeeded() {
    Guard guard(lock_);
    if (!changedAt_ || millis() - changedAt_ < kSaveDelayMs) return;
    changedAt_ = 0;
    saveData(data_);
}

bool Ambilight::import(const String& json) {
    Data data;
    if (!fromJson(json, data)) return false;
    saveData(data);
    return true;
}

Bridge Ambilight::bridge() const {
    Guard guard(lock_);
    Bridge b;
    b.ip = data_.ip;
    b.fingerprint = data_.fingerprint;
    b.key = data_.key;
    b.clientKey = data_.clientKey;
    return b;
}

void Ambilight::setStatus(const String& text) {
    Guard guard(lock_);
    if (status_ != text) Serial.printf("Status: %s\n", text.c_str());
    status_ = text;
}

String Ambilight::setup() {
    Guard guard(lock_);
    const bool paired = !data_.key.isEmpty();
    if (paired && !connected_) throw HueError(status_);
    JsonDocument doc;
    doc["paired"] = paired;
    doc["ip"] = data_.ip;
    JsonArray lamps = doc["lamps"].to<JsonArray>();
    for (const Lamp& l : lamps_) {
        JsonObject o = lamps.add<JsonObject>();
        o["id"] = l.id;
        o["name"] = l.name;
        o["room"] = l.room;
        o["sync"] = l.sync;
        o["color"] = l.color;
        o["segments"] = l.segments;
    }
    JsonObject placed = doc["placed"].to<JsonObject>();
    for (const auto& [id, p] : data_.placed) {
        JsonObject o = placed[id].to<JsonObject>();
        o["x"] = p.x;
        o["z"] = p.z;
        o["brightness"] = p.brightness;
        o["spread"] = p.spread;
    }
    const Settings& s = data_.settings;
    JsonObject settings = doc["settings"].to<JsonObject>();
    settings["on"] = s.on;
    settings["reverse"] = s.reverse;
    settings["brightness"] = s.brightness;
    settings["saturation"] = s.saturation;
    settings["smoothing"] = s.smoothing;
    settings["offset"] = s.offset;
    return text(doc);
}

String Ambilight::state() {
    Guard guard(lock_);
    JsonDocument doc;
    doc["status"] = status_;
    doc["poll"] = 130;
    JsonArray leds = doc["leds"].to<JsonArray>();
    if (showRing_ && positions_.size() * 3 == frame_.size()) {
        for (size_t i = 0; i < positions_.size(); i++) {
            JsonArray led = leds.add<JsonArray>();
            led.add(serialized(String(positions_[i].x, 3)));
            led.add(serialized(String(positions_[i].z, 3)));
            for (int k = 0; k < 3; k++) led.add(frame_[i * 3 + k]);
        }
    }
    JsonObject lamps = doc["lamps"].to<JsonObject>();
    for (const auto& [id, colors] : view_) {
        JsonArray list = lamps[id].to<JsonArray>();
        for (const auto& c : colors) {
            JsonArray rgb = list.add<JsonArray>();
            for (const float v : c) rgb.add(int(std::lround(v * 255)));
        }
    }
    return text(doc);
}

String Ambilight::find() {
    JsonDocument doc;
    JsonArray bridges = doc["bridges"].to<JsonArray>();
    const int count = MDNS.queryService("hue", "tcp");
    for (int i = 0; i < count; i++) bridges.add(MDNS.IP(i).toString());
    return text(doc);
}

String Ambilight::pair(JsonObjectConst body) {
    String ip = body["ip"] | "";
    ip.trim();
    IPAddress parsed;
    if (!parsed.fromString(ip)) throw HueError("Das ist keine gültige IP-Adresse.");
    if (!pending_ || pending_->ip != ip) {
        pending_.reset(new Bridge);
        pending_->ip = ip;
    }
    if (!pending_->pair()) return "{\"paired\":false}";
    const std::unique_ptr<Bridge> bridge = std::move(pending_);
    const std::vector<Lamp> lamps = bridge->lamps();
    Guard guard(lock_);
    if (data_.ip != ip) data_.area = "";
    data_.ip = ip;
    data_.fingerprint = bridge->fingerprint;
    data_.key = bridge->key;
    data_.clientKey = bridge->clientKey;
    lamps_ = lamps;
    connected_ = dirty_ = true;
    suggestPlayBars();
    changed();
    return "{\"paired\":true}";
}

void Ambilight::suggestPlayBars() {
    if (!data_.placed.empty()) return;
    const auto contains = [](String haystack, const char* needle) {
        haystack.toLowerCase();
        return haystack.indexOf(needle) >= 0;
    };
    std::vector<Lamp> bars;
    for (const Lamp& l : lamps_)
        if (l.sync && l.segments == 1 && contains(l.name + l.product, "play")) bars.push_back(l);
    if (bars.size() != 2) return;
    if (contains(bars[0].name, "rechts") || contains(bars[0].name, "right")) std::swap(bars[0], bars[1]);
    for (int i = 0; i < 2; i++) {
        Placement p;
        p.x = i ? 0.7f : -0.7f;
        p.z = -1.35f;
        data_.placed[bars[i].id] = p;
    }
}

String Ambilight::refresh() {
    const std::vector<Lamp> lamps = bridge().lamps();
    Guard guard(lock_);
    lamps_ = lamps;
    connected_ = true;
    return setup();
}

String Ambilight::place(JsonObjectConst body) {
    Guard guard(lock_);
    const String id = body["id"] | "";
    if (body["remove"] | false) {
        if (data_.placed.erase(id)) dirty_ = true;
    } else {
        const bool known = std::any_of(lamps_.begin(), lamps_.end(), [&](const Lamp& l) { return l.id == id && l.sync; });
        if (!known) throw HueError("Diese Lampe kann nicht synchronisiert werden.");
        if (!data_.placed.count(id)) dirty_ = true;
        Placement& p = data_.placed[id];
        update(body, "x", p.x, -2.2f, 2.2f);
        update(body, "z", p.z, -2, 2);
        update(body, "brightness", p.brightness, 0, 1.5f);
        update(body, "spread", p.spread, 0, 1.5f);
    }
    changed();
    return kOk;
}

String Ambilight::settings(JsonObjectConst body) {
    Guard guard(lock_);
    Settings& s = data_.settings;
    s.on = body["on"] | s.on;
    s.reverse = body["reverse"] | s.reverse;
    s.offset = body["offset"] | s.offset;
    update(body, "brightness", s.brightness, 0.1f, 2);
    update(body, "saturation", s.saturation, 0, 2.5f);
    update(body, "smoothing", s.smoothing, 0, 0.97f);
    changed();
    return kOk;
}

String Ambilight::blink(JsonObjectConst body) {
    String device;
    {
        Guard guard(lock_);
        for (const Lamp& l : lamps_)
            if (body["id"] == l.id) device = l.device;
    }
    if (!device.isEmpty()) bridge().identify(device);
    return kOk;
}

void Ambilight::receive() {
    static uint8_t packet[2 + kMaxLeds * 3 + 1];
    int size;
    while ((size = recv(socket_, packet, sizeof packet, 0)) >= 0) {
        if (size < 5 || size_t(size) == sizeof packet || packet[0] != kDrgb) continue;
        const size_t bytes = (size - 2) / 3 * 3;
        const uint32_t now = millis();
        Guard guard(lock_);
        frame_.assign(packet + 2, packet + 2 + bytes);
        lastFrame_ = now;
        if (std::any_of(frame_.begin(), frame_.end(), [](uint8_t v) { return v > 8; })) lastLight_ = now;
    }
}

bool Ambilight::active() const {
    const uint32_t now = millis();
    return !frame_.empty() && now - lastFrame_ < kNoDataMs && lastLight_ && now - lastLight_ < kAllBlackMs;
}

std::unique_ptr<HueStream> Ambilight::openStream(std::map<uint8_t, Channel>& channels) {
    std::map<String, Placement> placed;
    std::vector<Lamp> lamps;
    String area;
    bool dirty;
    {
        Guard guard(lock_);
        lamps = lamps_;
        area = data_.area;
        for (const Lamp& l : lamps_)
            if (const auto p = data_.placed.find(l.id); p != data_.placed.end()) placed.insert(*p);
        dirty = dirty_;
        dirty_ = false;
    }
    Bridge b = bridge();
    try {
        if (dirty) {
            area = b.saveArea(area, placed, lamps);
            Guard guard(lock_);
            if (data_.area != area) changed();
            data_.area = area;
        }
        channels = b.channels(area);
        if (channels.empty()) throw HueError("Bereich fehlt auf der Bridge, wird neu angelegt.");
    } catch (const HueError&) {
        Guard guard(lock_);
        dirty_ = true;
        throw;
    }
    return std::unique_ptr<HueStream>(new HueStream(b, area, b.pskIdentity()));
}

void Ambilight::taskEntry(void* self) { static_cast<Ambilight*>(self)->run(); }

void Ambilight::run() {
    std::unique_ptr<HueStream> stream;
    std::map<uint8_t, Channel> channels;
    std::map<uint8_t, color::Eased> eased;
    std::map<uint8_t, std::vector<float>> weights;
    std::map<uint8_t, color::Point> spots;
    std::tuple<size_t, int, bool> layout{0, 0, false};
    uint32_t retryAt = 0;
    int fails = 0;
    TickType_t wake = xTaskGetTickCount();

    const auto stop = [&] {
        stream.reset();
        eased.clear();
        Guard guard(lock_);
        view_.clear();
    };

    while (true) {
        if (xTaskGetTickCount() - wake > pdMS_TO_TICKS(5 * kFrameMs)) wake = xTaskGetTickCount();
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(kFrameMs));
        receive();

        Settings s;
        std::map<String, Placement> placed;
        std::vector<uint8_t> frame;
        bool paired, connected, dirty, isActive;
        {
            Guard guard(lock_);
            s = data_.settings;
            placed = data_.placed;
            frame = frame_;
            paired = !data_.key.isEmpty();
            connected = connected_;
            dirty = dirty_;
            isActive = showRing_ = active();
            if (retryNow_) retryAt = millis();
            retryNow_ = false;
            const auto wanted = std::make_tuple(frame.size() / 3, s.offset, s.reverse);
            if (wanted != layout) {
                layout = wanted;
                positions_ = color::ledPositions(frame.size() / 3, s.offset, s.reverse);
                weights.clear();
            }
        }
        const bool mayTry = int32_t(millis() - retryAt) >= 0;

        if (paired && !connected) {
            if (!mayTry) continue;
            setStatus("Verbinde mit der Bridge ...");
            try {
                refresh();
            } catch (const HueError& e) {
                setStatus(String("Fehler: ") + e.what());
                retryAt = millis() + 5000;
            }
            continue;
        }

        const bool wanted = paired && s.on && !placed.empty() && isActive;
        if (stream && (!wanted || dirty)) stop();
        if (!wanted) {
            setStatus(!paired           ? "Bridge noch nicht verbunden."
                      : !s.on           ? "Pausiert."
                      : placed.empty()  ? "Zieh eine Lampe an ihren Platz."
                                        : "Warte auf Farben vom Fernseher.");
            continue;
        }
        if (!stream) {
            if (!mayTry) continue;
            setStatus("Verbinde Lampen ...");
            try {
                stream = openStream(channels);
                weights.clear();
                fails = 0;
                setStatus("Lampen folgen dem Bild.");
            } catch (const HueError& e) {
                // right after switching, the bridge is sometimes not ready yet
                if (++fails > 2) setStatus(String("Fehler: ") + e.what());
                retryAt = millis() + (fails < 3 ? 1000 : 5000);
            }
            continue;
        }

        std::map<String, int> segments;
        for (const auto& [id, channel] : channels) segments[channel.lamp]++;
        std::map<uint8_t, color::Rgb> colors;
        std::map<String, std::vector<color::Rgb>> view;
        for (const auto& [id, channel] : channels) {
            const auto found = placed.find(channel.lamp);
            if (found == placed.end()) continue;
            const Placement& p = found->second;
            color::Point spot{p.x, p.z};
            if (const int n = segments[channel.lamp]; n > 1) spot.x += p.spread * (channel.segment / float(n - 1) * 2 - 1);
            auto& w = weights[id];
            if (w.empty() || spots[id].x != spot.x || spots[id].z != spot.z) {
                w = color::lampWeights(spot, positions_);
                spots[id] = spot;
            }
            const color::Rgb goal = color::boost(color::mix(w, frame.data()), s.saturation, s.brightness * p.brightness);
            color::ease(eased[id], goal, s.smoothing);
            colors[id] = eased[id].second;
            view[channel.lamp].push_back(eased[id].second);
        }
        if (!stream->send(colors)) {
            Serial.println("Connection to the bridge lost, reconnecting");
            stop();
            retryAt = millis() + 1000;
            continue;
        }
        Guard guard(lock_);
        view_ = std::move(view);
    }
}
