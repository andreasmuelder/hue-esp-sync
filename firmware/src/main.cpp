#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>

#include "ambilight.h"

SET_LOOP_TASK_STACK_SIZE(16 * 1024);

extern const char kPage[] asm("_binary_web_index_html_start");

namespace {
constexpr const char* kHostname = "hue-ambilight";
constexpr const char* kPortalSsid = "Hue-Ambilight";
constexpr const char* kPortalPassword = "ambilight";
constexpr const char* kUser = "admin";
constexpr int kBootButton = 0;
constexpr uint32_t kConnectMs = 25000, kPortalRetryMs = 180000, kResetHoldMs = 5000;

Ambilight ambilight;
WebServer server(80);
DNSServer dns;
String uiPassword;
bool portal = false;

String escapeHtml(String s) {
    s.replace("&", "&amp;");
    s.replace("<", "&lt;");
    s.replace("\"", "&quot;");
    return s;
}

void sendJson(int code, const String& body) {
    server.sendHeader("Cache-Control", "no-store");
    server.send(code, "application/json", body);
}

// Rejects foreign host names (DNS rebinding) and asks for the password, if one is set.
bool allowed() {
    String host = server.hostHeader();
    if (const int colon = host.indexOf(':'); colon >= 0) host = host.substring(0, colon);
    host.toLowerCase();
    if (host != WiFi.localIP().toString() && host != kHostname && host != String(kHostname) + ".local") {
        sendJson(403, "{\"error\":\"Unbekannte Adresse\"}");
        return false;
    }
    if (!uiPassword.isEmpty() && !server.authenticate(kUser, uiPassword.c_str())) {
        server.requestAuthentication();
        return false;
    }
    return true;
}

template <typename Action>
void answer(Action action) {
    try {
        sendJson(200, action());
    } catch (const std::exception& e) {
        JsonDocument doc;
        doc["error"] = e.what();
        String out;
        serializeJson(doc, out);
        sendJson(400, out);
    }
}

void onGet(const char* path, String (Ambilight::*action)()) {
    server.on(path, HTTP_GET, [action] {
        if (allowed()) answer([action] { return (ambilight.*action)(); });
    });
}

template <typename Action>
void onPost(const char* path, Action action) {
    server.on(path, HTTP_POST, [action] {
        if (!allowed()) return;
        // Other web sites cannot send this content type without permission.
        if (server.header("Content-Type") != "application/json") return sendJson(403, "{\"error\":\"JSON erwartet\"}");
        answer([action] {
            JsonDocument body;
            if (deserializeJson(body, server.arg("plain"))) throw HueError("Ungültige Anfrage.");
            return action(body.as<JsonObjectConst>());
        });
    });
}

void startApp() {
    Serial.printf("Ready: http://%s/ or http://%s.local/\n", WiFi.localIP().toString().c_str(), kHostname);
    MDNS.begin(kHostname);
    MDNS.addService("http", "tcp", 80);
    static const char* headers[] = {"Content-Type"};
    server.collectHeaders(headers, 1);
    server.on("/", HTTP_GET, [] {
        if (allowed()) server.send_P(200, "text/html; charset=utf-8", kPage);
    });
    onGet("/setup", &Ambilight::setup);
    onGet("/state", &Ambilight::state);
    onPost("/find", [](JsonObjectConst) { return ambilight.find(); });
    onPost("/refresh", [](JsonObjectConst) { return ambilight.refresh(); });
    onPost("/pair", [](JsonObjectConst b) { return ambilight.pair(b); });
    onPost("/place", [](JsonObjectConst b) { return ambilight.place(b); });
    onPost("/settings", [](JsonObjectConst b) { return ambilight.settings(b); });
    onPost("/blink", [](JsonObjectConst b) { return ambilight.blink(b); });
    server.onNotFound([] { sendJson(404, "{}"); });
    ambilight.begin();
}

void showPortal(const String& options) {
    server.send(200, "text/html; charset=utf-8",
        "<!doctype html><html lang=de><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Hue-Ambilight einrichten</title><style>body{font:17px system-ui;background:#26211e;color:#f4ece4;max-width:420px;"
        "margin:6vh auto;padding:0 20px}input,button{font:inherit;width:100%;box-sizing:border-box;padding:12px;margin:6px 0 18px;"
        "border-radius:8px;border:1px solid #4b413a;background:#322b27;color:inherit}button{background:#ffb45e;color:#2a1a08}"
        "small{color:#b9aa9d}</style><h1>Hue-Ambilight</h1><form method=post action=/save>"
        "<label>WLAN (2,4 GHz)<input name=ssid list=nets required maxlength=32></label><datalist id=nets>" + options +
        "</datalist><label>WLAN-Passwort<input name=pass type=password maxlength=63></label>"
        "<label>Passwort für die Bedienseite<input name=ui type=password maxlength=63></label>"
        "<small>Freiwillig. Benutzername ist dann admin.</small><button>Speichern</button></form>");
}

void startPortal() {
    portal = true;
    WiFi.mode(WIFI_AP_STA);
    WiFi.disconnect();
    String options;
    const int count = WiFi.scanNetworks();
    for (int i = 0; i < count; i++) options += "<option value=\"" + escapeHtml(WiFi.SSID(i)) + "\">";
    WiFi.softAP(kPortalSsid, kPortalPassword);
    dns.start(53, "*", WiFi.softAPIP());
    server.on("/save", HTTP_POST, [] {
        if (server.arg("ssid").isEmpty()) return server.send(400, "text/plain", "WLAN fehlt");
        Preferences prefs;
        prefs.begin("network", false);
        prefs.putString("ssid", server.arg("ssid"));
        prefs.putString("pass", server.arg("pass"));
        prefs.putString("ui", server.arg("ui"));
        prefs.end();
        server.send(200, "text/html; charset=utf-8",
                    "<meta charset=utf-8><body style='font:18px system-ui;padding:2em'>Gespeichert. Verbinde dein Handy "
                    "wieder mit deinem WLAN und öffne <b>http://hue-ambilight.local</b>");
        delay(1500);
        ESP.restart();
    });
    server.onNotFound([options] { showPortal(options); });
    Serial.printf("Setup: join the Wi-Fi \"%s\" and open http://%s/\n", kPortalSsid, WiFi.softAPIP().toString().c_str());
}

void handleResetButton() {
    static uint32_t pressedAt = 0;
    if (digitalRead(kBootButton) == HIGH) {
        pressedAt = 0;
        return;
    }
    if (!pressedAt) pressedAt = millis() | 1;
    if (millis() - pressedAt < kResetHoldMs) return;
    Serial.println("Forgetting the Wi-Fi settings");
    Preferences prefs;
    prefs.begin("network", false);
    prefs.clear();
    prefs.end();
    ESP.restart();
}

void handleSerial() {
    static String line;
    while (Serial.available()) {
        const char c = Serial.read();
        if (c != '\n') {
            if (line.length() < 8192) line += c;
            continue;
        }
        if (line.startsWith("IMPORT ")) {
            const bool ok = ambilight.import(line.substring(7));
            Serial.println(ok ? "IMPORT ok" : "IMPORT failed");
            delay(200);
            if (ok) ESP.restart();
        }
        line = "";
    }
}
}  // namespace

void setup() {
    Serial.setRxBufferSize(4096);
    Serial.begin(115200);
    pinMode(kBootButton, INPUT_PULLUP);
    Preferences prefs;
    prefs.begin("network", false);
    const String ssid = prefs.getString("ssid", ""), pass = prefs.getString("pass", "");
    uiPassword = prefs.getString("ui", "");
    prefs.end();

    WiFi.persistent(false);
    WiFi.setHostname(kHostname);
    if (!ssid.isEmpty()) {
        WiFi.mode(WIFI_STA);
        WiFi.setSleep(false);
        WiFi.begin(ssid.c_str(), pass.c_str());
        for (const uint32_t begin = millis(); WiFi.status() != WL_CONNECTED && millis() - begin < kConnectMs;) {
            handleResetButton();
            delay(50);
        }
    }
    if (WiFi.status() == WL_CONNECTED) startApp();
    else startPortal();
    server.begin();
}

void loop() {
    server.handleClient();
    handleResetButton();
    handleSerial();
    if (portal) {
        dns.processNextRequest();
        Preferences prefs;
        static const bool known = prefs.begin("network", true) && prefs.isKey("ssid");
        // The router may just have been slow after a power cut.
        if (known && millis() > kPortalRetryMs && WiFi.softAPgetStationNum() == 0) ESP.restart();
    } else {
        ambilight.persistIfNeeded();
    }
    delay(2);
}
