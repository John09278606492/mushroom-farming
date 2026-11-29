// Wireless firmware update (Arduino OTA) over the farm Wi-Fi.
//
// Once a board runs firmware with this, the laptop can update it on the same
// Wi-Fi without a USB cable:
//   arduino-cli upload -p <board ip> --protocol network --fqbn <fqbn> \
//     --input-dir <build> --upload-field password=<FB_PASSWORD from secrets.h>
// The boards must be built with PartitionScheme=min_spiffs (two app slots:
// the new firmware is written beside the running one, then swapped).
//
// The same file is in firmware/body, firmware/hmi and firmware/cam: keep them identical.
#pragma once
#include <WiFi.h>
#include <ArduinoOTA.h>

namespace ota {

inline bool started = false;
inline bool active = false;   // true while an update is being received

// Call often from loop(). Starts listening once the Wi-Fi is up.
// beforeUpdate runs when an update begins (e.g. switch the relays off).
inline void tick(const char *host, const char *password, void (*beforeUpdate)()) {
  if (!started) {
    if (WiFi.status() != WL_CONNECTED || !password || !*password) return;
    ArduinoOTA.setHostname(host);
    ArduinoOTA.setPassword(password);
    ArduinoOTA.onStart([beforeUpdate]() {
      active = true;
      if (beforeUpdate) beforeUpdate();
      Serial.println("OTA: update started");
    });
    ArduinoOTA.onEnd([]() { Serial.println("OTA: update done, restarting"); });
    ArduinoOTA.onError([](ota_error_t e) {
      active = false;
      Serial.printf("OTA: update failed (%u)\n", (unsigned)e);
    });
    ArduinoOTA.begin();
    started = true;
    Serial.printf("OTA: wireless update ready at %s (%s.local)\n", WiFi.localIP().toString().c_str(), host);
  }
  ArduinoOTA.handle();
}

}  // namespace ota
