#pragma once
#include <memory>

#include "bridge.h"
#include "model.h"

// Receives the TV picture, drives the lamps and answers the web interface.
class Ambilight {
public:
    void begin();
    void persistIfNeeded();
    bool import(const String& json);

    String setup();
    String state();
    String find();
    String pair(JsonObjectConst body);
    String refresh();
    String place(JsonObjectConst body);
    String settings(JsonObjectConst body);
    String blink(JsonObjectConst body);

private:
    static void taskEntry(void* self);
    void run();
    void receive();
    bool active() const;
    void setStatus(const String& text);
    void changed();
    void suggestPlayBars();
    std::unique_ptr<HueStream> openStream(std::map<uint8_t, Channel>& channels);
    Bridge bridge() const;

    mutable std::recursive_mutex lock_;
    Data data_;
    std::vector<Lamp> lamps_;
    bool connected_ = false, dirty_ = true, retryNow_ = false;
    uint32_t changedAt_ = 0;
    String status_ = "Starte ...";
    std::unique_ptr<Bridge> pending_;

    int socket_ = -1;
    std::vector<uint8_t> frame_;
    std::vector<color::Point> positions_;
    std::map<String, std::vector<color::Rgb>> view_;
    uint32_t lastFrame_ = 0, lastLight_ = 0;
    bool showRing_ = false;
};
