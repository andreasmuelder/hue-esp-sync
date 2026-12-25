#include "model.h"

#include <ArduinoJson.h>
#include <Preferences.h>

String toJson(const Data& data) {
    JsonDocument doc;
    doc["ip"] = data.ip;
    doc["fingerprint"] = data.fingerprint;
    doc["key"] = data.key;
    doc["clientkey"] = data.clientKey;
    doc["area"] = data.area;
    for (const auto& [id, p] : data.placed) {
        JsonObject o = doc["placed"][id].to<JsonObject>();
        o["x"] = p.x;
        o["z"] = p.z;
        o["brightness"] = p.brightness;
        o["spread"] = p.spread;
    }
    JsonObject s = doc["settings"].to<JsonObject>();
    s["on"] = data.settings.on;
    s["reverse"] = data.settings.reverse;
    s["brightness"] = data.settings.brightness;
    s["saturation"] = data.settings.saturation;
    s["smoothing"] = data.settings.smoothing;
    s["offset"] = data.settings.offset;
    String out;
    serializeJson(doc, out);
    return out;
}

bool fromJson(const String& json, Data& data) {
    JsonDocument doc;
    if (deserializeJson(doc, json) || !doc.is<JsonObject>()) return false;
    Data d;
    d.ip = doc["ip"] | "";
    d.fingerprint = doc["fingerprint"] | "";
    d.key = doc["key"] | "";
    d.clientKey = doc["clientkey"] | "";
    d.area = doc["area"] | "";
    for (JsonPair kv : doc["placed"].as<JsonObject>()) {
        Placement p;
        p.x = kv.value()["x"] | p.x;
        p.z = kv.value()["z"] | p.z;
        p.brightness = kv.value()["brightness"] | p.brightness;
        p.spread = kv.value()["spread"] | p.spread;
        d.placed[kv.key().c_str()] = p;
    }
    JsonObject s = doc["settings"];
    d.settings.on = s["on"] | d.settings.on;
    d.settings.reverse = s["reverse"] | d.settings.reverse;
    d.settings.brightness = s["brightness"] | d.settings.brightness;
    d.settings.saturation = s["saturation"] | d.settings.saturation;
    d.settings.smoothing = s["smoothing"] | d.settings.smoothing;
    d.settings.offset = s["offset"] | d.settings.offset;
    data = d;
    return true;
}

Data loadData() {
    Preferences prefs;
    prefs.begin("ambilight", true);
    std::vector<char> raw(prefs.getBytesLength("data") + 1, 0);
    if (raw.size() > 1) prefs.getBytes("data", raw.data(), raw.size() - 1);
    prefs.end();
    Data data;
    fromJson(raw.data(), data);
    return data;
}

void saveData(const Data& data) {
    const String json = toJson(data);
    Preferences prefs;
    prefs.begin("ambilight", false);
    prefs.putBytes("data", json.c_str(), json.length());
    prefs.end();
}
