#pragma once
#include <Arduino.h>

#include <map>
#include <mutex>
#include <vector>

struct Lamp {
    String id, device, name, room, product;
    bool sync = false, color = false;
    int segments = 1;
};

struct Placement {
    float x = 0, z = 0, brightness = 1, spread = 0.8f;
};

struct Settings {
    bool on = true, reverse = false;
    float brightness = 1, saturation = 1, smoothing = 0.82f;
    int offset = 0;
};

struct Data {
    String ip, fingerprint, key, clientKey, area;
    std::map<String, Placement> placed;
    Settings settings;
};

String toJson(const Data& data);
bool fromJson(const String& json, Data& data);
Data loadData();
void saveData(const Data& data);
