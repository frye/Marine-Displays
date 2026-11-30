#include "nmea0183_network.h"
#include "nmea0183_retry.h"

#include <Preferences.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <new>

namespace nmea0183 {
static Settings config;
static bool loaded = false;
static volatile bool running = false;
static TaskHandle_t task_handle = nullptr;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static char status[160] = "Not started";
static Counters counts;
static uint32_t last_update = 0;
static bool has_update = false;

const Settings& settings() {
    if (!loaded) {
        Preferences p;
        if (p.begin("n0183", true)) {
            config.mode = p.getUChar("mode", 0);
            config.host = p.getString("host", "");
            config.port = p.getUShort("port", 0);
            p.end();
        }
        loaded = true;
    }
    return config;
}
bool enabled() { return settings().mode != 0; }

static String escape(String text) {
    text.replace("&", "&amp;"); text.replace("<", "&lt;"); text.replace(">", "&gt;");
    text.replace("\"", "&quot;"); text.replace("'", "&#39;");
    return text;
}
bool read_settings(WebServer& server, Settings& out, String& problem, bool n2k) {
    out = settings();
    if (!server.hasArg("src")) return true; // Older clients keep the source.
    String source = server.arg("src");
    if (!parse_source(source.c_str(), n2k, out.mode)) { problem = "Unknown data source."; return false; }
    if (!out.mode) return true; // Preserve inactive NMEA0183 endpoint.
    out.host = server.arg("n0183_host"); out.host.trim();
    if (!parse_port(server.arg("n0183_port").c_str(), out.port)) problem = "Enter an NMEA0183 port from 1 to 65535.";
    if (out.mode == 1 && !valid_host(out.host.c_str()))
        problem = "Enter an NMEA0183 DNS hostname or IPv4 address, without protocol, port or path.";
    return problem.length() == 0;
}
bool save_settings(const Settings& value) {
    Preferences p;
    if (!p.begin("n0183", false)) { Serial.println("[NMEA0183] Cannot open settings"); return false; }
    bool ok = p.putUChar("mode", value.mode) == 1 &&
              p.putString("host", value.host) == value.host.length() &&
              p.putUShort("port", value.port) == 2;
    p.end();
    if (!ok) Serial.println("[NMEA0183] Failed to save settings");
    return ok;
}
String network_form(bool n2k, bool n2k_wifi) {
    const auto& s = settings();
    auto sel = [](bool on) { return on ? " selected" : ""; };
    String html = "<h3>Data source</h3><div class='form-row'><label>Source:</label>"
                  "<select name='src' id='datasrc' onchange='nmeaSourceChanged()'>";
    if (n2k) {
        html += String("<option value='can'") + sel(!s.mode && !n2k_wifi) + ">CAN port (NMEA2000)</option>";
        html += String("<option value='wifi'") + sel(!s.mode && n2k_wifi) + ">WiFi gateway (NMEA2000)</option>";
    } else html += String("<option value='sk'") + sel(!s.mode) + ">Signal K</option>";
    html += String("<option value='tcp0183'") + sel(s.mode == 1) + ">TCP client (NMEA0183)</option>";
    html += String("<option value='udp0183'") + sel(s.mode == 2) + ">UDP listener (NMEA0183)</option></select></div>";
    html += "<div id='n0183fields'><div class='form-row' id='n0183hostrow'><label>Remote hostname/IP:</label>"
            "<input name='n0183_host' maxlength='253' value='" + escape(s.host) + "' placeholder='e.g. remote.rdsensing.com'></div>";
    html += "<div class='form-row'><label>Port:</label><input name='n0183_port' type='number' min='1' max='65535' value='" +
            (s.port ? String(s.port) : String("")) + "'></div>";
    html += "<p>TCP connects to your gateway or remote relay using its assigned port. UDP listens on the display's local port. "
            "Receive only; plain NMEA0183 sentences, not NMEA2000 gateway frames. No TLS or login.</p>"
            "<p>Only values supplied by supported sentences are available. See the NMEA0183 sentence/path table in the project README. "
            "XDR requires an exact documented transducer name; unknown names are not guessed.</p>"
            "<pre id='n0183status' style='white-space:pre-wrap'>Checking NMEA0183 status...</pre></div>"
            "<script>function nmeaSourceChanged(){"
            "var s=document.getElementById('datasrc').value;"
            "document.getElementById('n0183fields').style.display=(s==='tcp0183'||s==='udp0183')?'':'none';"
            "document.getElementById('n0183hostrow').style.display=s==='tcp0183'?'':'none';"
            "function active(id,on){var e=document.getElementById(id);if(!e)return;e.style.display=on?'':'none';"
            "e.querySelectorAll('input,select').forEach(function(i){i.disabled=!on;});}"
            "active('n0183fields',s==='tcp0183'||s==='udp0183');"
            "active('n2kgw',s==='wifi');active('skconfig',s==='sk');}"
            "function poll0183(){fetch('/nmea0183-status').then(function(r){return r.json();}).then(function(d){"
            "document.getElementById('n0183status').textContent=d.status+'\\nSupported sentences: '+d.accepted+"
            "'; malformed/checksum: '+d.bad+'; unsupported: '+d.unsupported+'\\nLast valid update: '+"
            "(d.age_ms===null?'never':Math.floor(d.age_ms/1000)+' s ago');"
            "}).catch(function(){document.getElementById('n0183status').textContent='Status unavailable';});}"
            "document.addEventListener('DOMContentLoaded',nmeaSourceChanged);poll0183();setInterval(poll0183,3000);</script>";
    return html;
}
static void set_status(const char* text) {
    bool changed;
    portENTER_CRITICAL(&mux);
    changed = strcmp(status, text) != 0;
    snprintf(status, sizeof(status), "%s", text);
    portEXIT_CRITICAL(&mux);
    if (changed) Serial.printf("[NMEA0183] %s\n", text);
}
String status_json() {
    char text[sizeof(status)];
    Counters snapshot;
    uint32_t last;
    bool seen;
    portENTER_CRITICAL(&mux);
    strcpy(text, status); snapshot = counts; last = last_update; seen = has_update;
    portEXIT_CRITICAL(&mux);
    // Status strings are fixed internal text, never endpoint or packet content.
    return String("{\"status\":\"") + (enabled() ? text : "Not selected") +
        "\",\"accepted\":" + snapshot.accepted + ",\"bad\":" + snapshot.bad +
        ",\"unsupported\":" + snapshot.unsupported + ",\"age_ms\":" +
        (seen ? String(millis() - last) : String("null")) + "}";
}
static void receiver(void* argument) {
    auto* decoder = static_cast<Decoder*>(argument);
    const auto& s = settings();
    WiFiClient client;
    WiFiUDP udp;
    bool listening = false;
    uint8_t buffer[1024];
    RetryTimer retry;
    uint32_t last_bytes = 0;
    while (running) {
        uint32_t now = millis();
        if (WiFi.status() != WL_CONNECTED) {
            client.stop(); if (listening) udp.stop();
            listening = false; decoder->reset(); retry.reset();
            set_status("Waiting for WiFi");
            vTaskDelay(pdMS_TO_TICKS(250)); continue;
        }
        if (s.mode == 1) {
            if (!client.connected() && !client.available()) {
                if (retry.waiting(now)) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }
                client.stop(); decoder->reset();
                set_status("Connecting (TCP)");
                if (!client.connect(s.host.c_str(), s.port, 3000)) {
                    set_status("TCP connection failed; retrying"); retry.schedule(millis(), 5000);
                    vTaskDelay(pdMS_TO_TICKS(10)); continue;
                }
                client.setNoDelay(true); last_bytes = millis(); retry.reset();
                set_status("Connected (TCP), waiting for valid NMEA0183");
            }
            int n = client.read(buffer, sizeof(buffer));
            if (n > 0) { decoder->feed(buffer, n, millis()); last_bytes = millis(); }
            if (millis() - last_bytes > 30000) {
                client.stop(); decoder->reset(); retry.schedule(millis(), 1000);
                set_status("TCP idle for 30 s; reconnecting");
            }
        } else {
            if (!listening) {
                listening = udp.begin(s.port);
                if (!listening) {
                    set_status("Cannot bind UDP port; retrying");
                    vTaskDelay(pdMS_TO_TICKS(2000)); continue;
                }
                set_status("Listening (UDP), waiting for valid NMEA0183");
            }
            int packet = udp.parsePacket();
            if (packet > 0) {
                uint64_t source = (static_cast<uint64_t>(static_cast<uint32_t>(udp.remoteIP())) << 16) | udp.remotePort();
                size_t received = 0;
                int n;
                while ((n = udp.read(buffer, sizeof(buffer))) > 0) {
                    decoder->feed(buffer, n, millis(), source);
                    received += n;
                    if (received >= 8192) { udp.flush(); break; }
                }
                decoder->end_datagram();
            }
        }
        const auto& current = decoder->counters();
        bool updated;
        bool stale;
        portENTER_CRITICAL(&mux);
        updated = current.updates != counts.updates;
        counts = current;
        if (updated) { has_update = true; last_update = millis(); }
        stale = has_update && millis() - last_update > 10000;
        portEXIT_CRITICAL(&mux);
        if (updated) set_status(s.mode == 1 ? "Receiving valid NMEA0183 (TCP)" : "Receiving valid NMEA0183 (UDP)");
        else if (stale) set_status("No valid NMEA0183 update for 10 s");
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    client.stop(); if (listening) udp.stop();
    delete decoder;
    set_status("Stopped");
    task_handle = nullptr;
    vTaskDelete(nullptr);
}
bool start(Sink& sink) {
    if (running) return true;
    if (task_handle) { set_status("Previous NMEA0183 task is still stopping"); return false; }
    const auto& s = settings();
    if ((s.mode != 1 && s.mode != 2) || !s.port || (s.mode == 1 && !valid_host(s.host.c_str()))) {
        set_status("Invalid NMEA0183 configuration"); return false;
    }
    auto* decoder = new (std::nothrow) Decoder(sink);
    if (!decoder) { set_status("Cannot allocate NMEA0183 decoder"); return false; }
    counts = Counters(); has_update = false;
    running = true;
    if (xTaskCreatePinnedToCore(receiver, "NMEA0183", 8192, decoder, 3, &task_handle, 0) != pdPASS) {
        running = false; delete decoder; set_status("Cannot start NMEA0183 task"); return false;
    }
    return true;
}
void stop() { running = false; }
} // namespace nmea0183
