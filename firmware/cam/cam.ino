// ESP32-CAM (AI Thinker) for the grow room.
//
// - Gets the farm Wi-Fi from the body over ESP-NOW (wifi_share.h), so the
//   Wi-Fi is only ever set on the HMI Wi-Fi page. Remembers it.
// - Serves a fresh photo at http://<ip>/capture (the HMI camera page).
// - Every PHOTO_EVERY_MIN uploads a photo to Firebase farm1/camera/latest
//   (the phone app checks it with the harvest model) and keeps a copy in
//   farm1/camera/history for training our own model later. Each photo is
//   taken under the grow light: it asks the body to switch it on (ESP-NOW),
//   tries up to LIGHT_TRIES photos until bright enough, then the light goes
//   back off; still dark = skipped until the next photo.
// - Writes its address to farm1/camera/info; the body passes it to the HMI.
//
// Board: AI Thinker ESP32-CAM (esp32:esp32:esp32cam), flashed through the
// ESP32-CAM-MB board. secrets.h = a copy of firmware/body/secrets.h.

#include "esp_camera.h"
#include "img_converters.h"
#include "cam_types.h"
#include <WiFi.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <base64.h>
#include <time.h>
#include "wifi_share.h"
#include "ota.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy firmware/body/secrets.h to firmware/cam/secrets.h"
#endif

static const char *FW_VERSION = "cam-1.5";
static const uint32_t PHOTO_EVERY_MIN = 30;
static const bool KEEP_HISTORY = true;          // photos for retraining (about 2 MB a day)
static const uint32_t INFO_EVERY_MS = 10UL * 60 * 1000;
static const uint32_t JOIN_TIMEOUT_MS = 20000;  // then listen for the body's Wi-Fi
static const int BRIGHT_ENOUGH = 60;            // average brightness 0-255; darker = try again
static const int LIGHT_TRIES = 10;              // photos to try with the light on, then skip until next time
static const uint32_t LIGHT_TRY_GAP_MS = 2000;  // lets the camera adjust to the light between tries

// AI Thinker pins
#define PWDN_GPIO_NUM 32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM 0
#define SIOD_GPIO_NUM 26
#define SIOC_GPIO_NUM 27
#define Y9_GPIO_NUM 35
#define Y8_GPIO_NUM 34
#define Y7_GPIO_NUM 39
#define Y6_GPIO_NUM 36
#define Y5_GPIO_NUM 21
#define Y4_GPIO_NUM 19
#define Y3_GPIO_NUM 18
#define Y2_GPIO_NUM 5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM 23
#define PCLK_GPIO_NUM 22
#define FLASH_LED_PIN 4

WebServer server(80);
Preferences prefs;
SemaphoreHandle_t camMutex;
bool cameraOk = false;

// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------
bool softJpeg = false;              // sensor has no JPEG output: convert on the ESP32
String sensorName = "none";

esp_err_t cameraInit(pixformat_t format, framesize_t size, int fbCount) {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM; c.pin_d1 = Y3_GPIO_NUM; c.pin_d2 = Y4_GPIO_NUM; c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM; c.pin_d5 = Y7_GPIO_NUM; c.pin_d6 = Y8_GPIO_NUM; c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM; c.pin_pclk = PCLK_GPIO_NUM;
  c.pin_vsync = VSYNC_GPIO_NUM; c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM; c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM; c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = format;
  c.frame_size = size;
  c.jpeg_quality = 12;            // about 20-40 KB
  c.fb_count = fbCount;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = fbCount > 1 ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY;
  return esp_camera_init(&c);
}

void noteSensor() {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return;
  camera_sensor_info_t *info = esp_camera_sensor_get_info(&s->id);
  sensorName = info ? String(info->name) : "PID 0x" + String(s->id.PID, HEX);
  Serial.printf("CAM: sensor %s (PID 0x%x)\n", sensorName.c_str(), s->id.PID);
}

bool cameraBegin() {
  // 640x480 JPEG straight from the sensor (OV2640/OV3660/OV5640).
  if (cameraInit(PIXFORMAT_JPEG, FRAMESIZE_VGA, 2) == ESP_OK) {
    noteSensor();
    Serial.println("CAM: camera ready (JPEG from the sensor)");
    return true;
  }
  esp_camera_deinit();
  // Sensors without JPEG (e.g. GC0308, OV7670): take raw pictures and
  // make the JPEG on the ESP32.
  if (cameraInit(PIXFORMAT_RGB565, FRAMESIZE_VGA, 1) == ESP_OK ||
      (esp_camera_deinit(), cameraInit(PIXFORMAT_RGB565, FRAMESIZE_QVGA, 1)) == ESP_OK) {
    softJpeg = true;
    noteSensor();
    Serial.println("CAM: camera ready (JPEG made on the ESP32)");
    return true;
  }
  esp_camera_deinit();
  Serial.println("CAM: camera failed. Check the ribbon: fully in, latch closed, not upside down.");
  return false;
}

// Average brightness of a raw RGB565 frame (every 8th pixel is plenty).
int frameBrightness(const camera_fb_t *fb) {
  if (fb->format != PIXFORMAT_RGB565 || fb->len < 2) return -1;
  uint32_t sum = 0, n = 0;
  for (size_t i = 0; i + 1 < fb->len; i += 16) {
    uint16_t px = (fb->buf[i] << 8) | fb->buf[i + 1];   // high byte first
    uint32_t r = ((px >> 11) & 31) * 255 / 31, g = ((px >> 5) & 63) * 255 / 63, b = (px & 31) * 255 / 31;
    sum += (r * 77 + g * 150 + b * 29) >> 8;
    n++;
  }
  return n ? sum / n : -1;
}

// A fresh photo (the first frame after a pause can be stale). Release with photoDone().
bool takePhoto(Photo &p) {
  if (!cameraOk) return false;
  xSemaphoreTake(camMutex, portMAX_DELAY);
  camera_fb_t *fb = esp_camera_fb_get();
  if (fb) { esp_camera_fb_return(fb); fb = esp_camera_fb_get(); }
  if (!fb) { xSemaphoreGive(camMutex); return false; }
  p.fb = fb;
  p.brightness = frameBrightness(fb);
  if (!softJpeg) { p.buf = fb->buf; p.len = fb->len; return true; }
  uint8_t *jpg = nullptr;
  size_t len = 0;
  bool ok = frame2jpg(fb, 80, &jpg, &len);
  esp_camera_fb_return(fb);
  p.fb = nullptr;
  if (!ok) { xSemaphoreGive(camMutex); return false; }
  p.buf = jpg; p.len = len; p.converted = true;
  return true;
}

void photoDone(Photo &p) {
  if (p.converted) free(p.buf);
  if (p.fb) esp_camera_fb_return(p.fb);
  p = Photo();
  xSemaphoreGive(camMutex);
}

// ---------------------------------------------------------------------------
// Wi-Fi: saved network, else listen for the body's hand-over
// ---------------------------------------------------------------------------
String wifiSsid, wifiPass;
volatile bool gotShare = false;          // set by the ESP-NOW callback, cleared by wifiTick()
String sharedSsid, sharedPass;
uint32_t joinStartedAt = 0;
bool searching = false;
uint8_t searchChannel = 1;
uint32_t channelSince = 0;

// Runs in the Wi-Fi task. Only writes while the last packet has been taken.
void onShare(const esp_now_recv_info_t *, const uint8_t *data, int len) {
  if (gotShare) return;
  String s, p;
  if (!wifishare::decode(data, len, FB_PASSWORD, s, p)) return;
  sharedSsid = s;
  sharedPass = p;
  gotShare = true;
}

void joinWifi() {
  searching = false;
  if (wifiSsid.isEmpty()) return;
  WiFi.disconnect();
  delay(100);
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  joinStartedAt = millis();
  Serial.printf("CAM: joining \"%s\"\n", wifiSsid.c_str());
}

void startSearching() {
  WiFi.disconnect();
  searching = true;
  searchChannel = 1;
  channelSince = millis();
  esp_wifi_set_channel(searchChannel, WIFI_SECOND_CHAN_NONE);
  Serial.println("CAM: waiting for the Wi-Fi from the body (body must be on and online)");
}

void wifiTick() {
  if (gotShare) {
    String s = sharedSsid, p = sharedPass;
    gotShare = false;
    if (s != wifiSsid || p != wifiPass || WiFi.status() != WL_CONNECTED) {
      bool isNew = s != wifiSsid || p != wifiPass;
      wifiSsid = s;
      wifiPass = p;
      if (isNew) {
        prefs.putString("ssid", wifiSsid);
        prefs.putString("pass", wifiPass);
        Serial.printf("CAM: got Wi-Fi \"%s\" from the body, saved\n", wifiSsid.c_str());
      }
      if (isNew || searching) joinWifi();
    }
  }
  if (WiFi.status() == WL_CONNECTED) return;
  if (searching) {
    // Hop through the channels; the body sends every 2 s on its router's channel.
    if (millis() - channelSince > 2500) {
      channelSince = millis();
      if (++searchChannel > 13) {
        searchChannel = 1;
        if (wifiSsid.length()) { joinWifi(); return; }   // try the saved network again each round
      }
      esp_wifi_set_channel(searchChannel, WIFI_SECOND_CHAN_NONE);
    }
  } else if (wifiSsid.isEmpty() || millis() - joinStartedAt > JOIN_TIMEOUT_MS) {
    startSearching();
  }
}

// ---------------------------------------------------------------------------
// Web server for the HMI
// ---------------------------------------------------------------------------
void handleCapture() {
  Photo p;
  if (!takePhoto(p)) { server.send(503, "text/plain", "camera not ready"); return; }
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(p.len);
  server.send(200, "image/jpeg", "");
  server.sendContent((const char *)p.buf, p.len);
  photoDone(p);
}

void handleRoot() {
  server.send(200, "text/html",
              "<!doctype html><meta name=viewport content='width=device-width'>"
              "<title>Grow room camera</title><body style='margin:0;background:#111'>"
              "<img src='/capture' style='width:100%'></body>");
}

// ---------------------------------------------------------------------------
// Firebase (same REST calls as the body)
// ---------------------------------------------------------------------------
WiFiClientSecure tls;
String idToken, refreshToken;
uint32_t tokenExpiresAt = 0;

bool authPost(const String &url, const String &body, const char *type, JsonDocument &doc) {
  HTTPClient a;
  a.setTimeout(10000);
  if (!a.begin(tls, url)) return false;
  a.addHeader("Content-Type", type);
  int code = a.POST(body);
  String resp = a.getString();
  a.end();
  tls.stop();
  if (code != 200) {
    Serial.printf("CAM: sign-in failed (%d) %s\n", code, resp.substring(0, 120).c_str());
    return false;
  }
  return deserializeJson(doc, resp) == DeserializationError::Ok;
}

bool signIn() {
  JsonDocument req, doc;
  req["email"] = FB_EMAIL;
  req["password"] = FB_PASSWORD;
  req["returnSecureToken"] = true;
  String body;
  serializeJson(req, body);
  if (!authPost(String("https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=") + FB_API_KEY,
                body, "application/json", doc))
    return false;
  idToken = (const char *)(doc["idToken"] | "");
  refreshToken = (const char *)(doc["refreshToken"] | "");
  uint32_t secs = doc["expiresIn"].as<String>().toInt();
  tokenExpiresAt = millis() + (secs > 300 ? secs - 300 : 60) * 1000UL;
  Serial.println("CAM: signed in to Firebase");
  return idToken.length() > 0;
}

bool ensureAuth() {
  if (idToken.length() && (int32_t)(millis() - tokenExpiresAt) < 0) return true;
  if (refreshToken.length()) {
    JsonDocument doc;
    if (authPost(String("https://securetoken.googleapis.com/v1/token?key=") + FB_API_KEY,
                 "grant_type=refresh_token&refresh_token=" + refreshToken,
                 "application/x-www-form-urlencoded", doc)) {
      idToken = (const char *)(doc["id_token"] | "");
      refreshToken = (const char *)(doc["refresh_token"] | "");
      uint32_t secs = doc["expires_in"].as<String>().toInt();
      tokenExpiresAt = millis() + (secs > 300 ? secs - 300 : 60) * 1000UL;
      if (idToken.length()) return true;
    }
  }
  return signIn();
}

int dbPut(const String &path, const String &body) {
  HTTPClient h;
  h.setReuse(false);
  h.setTimeout(15000);
  h.setConnectTimeout(5000);
  int code = -1;
  for (int attempt = 0; attempt < 2 && code <= 0; attempt++) {
    if (!h.begin(tls, String(FB_DB_URL) + "/farm1/" + path + ".json?print=silent&auth=" + idToken)) continue;
    h.addHeader("Content-Type", "application/json");
    code = h.PUT(body);
    h.end();
    tls.stop();
  }
  if (code == 204) code = 200;
  if (code == 401) idToken = "";
  if (code != 200) Serial.printf("CAM: PUT %s -> %d (heap %u)\n", path.c_str(), code, ESP.getFreeHeap());
  return code;
}

bool clockSet() { return time(nullptr) > 1735689600; }   // after 2025-01-01

bool uploadInfo() {
  String ip = WiFi.localIP().toString();
  String body = "{\"ip\":\"" + ip + "\",\"rssi\":" + String(WiFi.RSSI()) + ",\"fw\":\"" + FW_VERSION +
                "\",\"camera\":" + (cameraOk ? "true" : "false") + ",\"sensor\":\"" + sensorName + "\"" + ",\"updatedAt\":{\".sv\":\"timestamp\"}}";
  return dbPut("camera/info", body) == 200;
}

// Ask the body for the grow light (wifi_share.h). Sent a few times: the
// radio gives no delivery receipt for broadcasts.
void askLight(bool on) {
  if (!esp_now_is_peer_exist(wifishare::BROADCAST)) {
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, wifishare::BROADCAST, 6);
    peer.channel = 0;              // the channel the Wi-Fi is on
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;          // the packet is AES-encrypted itself
    if (esp_now_add_peer(&peer) != ESP_OK) return;
  }
  uint8_t pkt[wifishare::LIGHT_LEN];
  for (int i = 0; i < 3; i++) {
    wifishare::encodeLight(on, FB_PASSWORD, pkt);
    esp_now_send(wifishare::BROADCAST, pkt, sizeof pkt);
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// Every harvest photo is taken under the grow light, so all photos look
// alike for the harvest model (day or night). The body switches the light on
// (if it is already on, it stays on afterwards); up to LIGHT_TRIES photos
// until one is bright enough, then the light goes back off.
volatile bool pretendDark = false;   // USB command PHOTO_DARK: test the dark path in daylight

Shot brightPhoto(Photo &p) {
  int need = pretendDark ? 256 : BRIGHT_ENOUGH;
  pretendDark = false;
  Serial.println("CAM: asking the body for the grow light");
  bool ok = false, anyPhoto = false;
  for (int i = 1; i <= LIGHT_TRIES && !ok; i++) {
    askLight(true);                // again each try, in case one was missed
    vTaskDelay(pdMS_TO_TICKS(LIGHT_TRY_GAP_MS));
    if (!takePhoto(p)) continue;
    anyPhoto = true;
    Serial.printf("CAM: try %d/%d brightness %d\n", i, LIGHT_TRIES, p.brightness);
    if (p.brightness < 0 || p.brightness >= need) ok = true;
    else photoDone(p);
  }
  askLight(false);
  if (ok) return SHOT_OK;
  if (!anyPhoto) return SHOT_FAILED;
  Serial.printf("CAM: still dark after %d tries, skipping until the next photo\n", LIGHT_TRIES);
  return SHOT_DARK;
}

// True when this photo time is finished (uploaded, or skipped because it
// stayed dark); false = try again in a minute.
bool uploadPhoto() {
  Photo p;
  Shot shot = brightPhoto(p);
  if (shot == SHOT_DARK) return true;
  if (shot == SHOT_FAILED) return false;
  String b64 = base64::encode(p.buf, p.len);
  size_t jpegLen = p.len;
  int brightness = p.brightness;
  photoDone(p);
  uint64_t ts = (uint64_t)time(nullptr) * 1000ULL;
  String body;
  body.reserve(b64.length() + 48);
  body = "{\"ts\":";
  body += String((double)ts, 0);
  body += ",\"image\":\"";
  body += b64;
  body += "\"}";
  b64 = String();
  bool ok = dbPut("camera/latest", body) == 200;
  if (ok && KEEP_HISTORY) dbPut("camera/history/" + String((double)ts, 0), body);
  Serial.printf("CAM: photo %u bytes, brightness %d -> Firebase %s\n", (unsigned)jpegLen, brightness, ok ? "OK" : "failed");
  return ok;
}

volatile bool photoNow = false;   // USB command PHOTO: take one now (testing)

void cloudTask(void *) {
  tls.setInsecure();   // same as the body; TODO: pin the Google root certificate
  tls.setHandshakeTimeout(15);
  uint32_t lastInfo = 0, lastPhoto = 0;
  bool photoEver = false;
  String lastIp;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (WiFi.status() != WL_CONNECTED || !clockSet() || ota::active) continue;
    if (!ensureAuth()) { vTaskDelay(pdMS_TO_TICKS(30000)); continue; }
    String ip = WiFi.localIP().toString();
    if (ip != lastIp || millis() - lastInfo > INFO_EVERY_MS || lastInfo == 0) {
      if (uploadInfo()) { lastIp = ip; lastInfo = millis() | 1; }
    }
    if (!photoEver || photoNow || millis() - lastPhoto > PHOTO_EVERY_MIN * 60000UL) {
      photoNow = false;
      if (uploadPhoto()) { photoEver = true; lastPhoto = millis(); }
      else vTaskDelay(pdMS_TO_TICKS(60000));   // try again in a minute
    }
  }
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\nCAM: %s starting, PSRAM %u KB\n", FW_VERSION, ESP.getPsramSize() / 1024);
  pinMode(FLASH_LED_PIN, OUTPUT);
  digitalWrite(FLASH_LED_PIN, LOW);   // the bright flash LED stays off; the grow light is the light
  camMutex = xSemaphoreCreateMutex();
  cameraOk = cameraBegin();

  prefs.begin("camwifi", false);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  if (wifiSsid.isEmpty() && strncmp(WIFI_SSID, "your-", 5) && strncmp(WIFI_SSID, "FILL IN", 7)) {
    wifiSsid = WIFI_SSID;            // first boot: the network in secrets.h, until the body sends one
    wifiPass = WIFI_PASSWORD;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setMinSecurity(WIFI_AUTH_OPEN);
  WiFi.setAutoReconnect(true);
  if (esp_now_init() == ESP_OK) esp_now_register_recv_cb(onShare);
  else Serial.println("CAM: ESP-NOW failed; only the saved Wi-Fi will be used");
  configTzTime("PST-8", "pool.ntp.org", "time.google.com");
  if (wifiSsid.length()) joinWifi(); else startSearching();

  server.on("/", handleRoot);
  server.on("/capture", handleCapture);
  xTaskCreatePinnedToCore(cloudTask, "cloud", 12288, nullptr, 1, nullptr, 0);
}

// USB test commands (115200 baud): STAT, PHOTO, PHOTO_DARK, NOW_OFF, NOW_ON
void serialCommands() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 40) line += c; continue; }
    line.trim();
    if (line == "PHOTO") { photoNow = true; Serial.println("CAM: photo requested"); }
    else if (line == "PHOTO_DARK") { pretendDark = true; photoNow = true; Serial.println("CAM: photo requested, pretending it is dark"); }
    else if (line == "NOW_OFF") { esp_now_deinit(); Serial.println("CAM: ESP-NOW off"); }
    else if (line == "NOW_ON") { if (esp_now_init() == ESP_OK) esp_now_register_recv_cb(onShare); Serial.println("CAM: ESP-NOW on"); }
    else if (line == "STAT") {
      wifi_ps_type_t ps;
      esp_wifi_get_ps(&ps);
      Serial.printf("CAM: ip %s ch %d rssi %d ps %d heap %u psram %u\n", WiFi.localIP().toString().c_str(),
                    WiFi.channel(), WiFi.RSSI(), (int)ps, ESP.getFreeHeap(), ESP.getFreePsram());
    }
    line = "";
  }
}

void loop() {
  static bool wasUp = false, serverStarted = false;
  static uint32_t lastBeat = 0;
  ota::tick("mushroom-cam", FB_PASSWORD, nullptr);
  if (ota::active) return;
  wifiTick();
  serialCommands();
  bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wasUp) {
    searching = false;
    WiFi.setSleep(false);   // again after joining: a dozing radio misses incoming connections
    if (!serverStarted) { server.begin(); serverStarted = true; }
    Serial.printf("CAM: Wi-Fi up, open http://%s/capture\n", WiFi.localIP().toString().c_str());
  }
  wasUp = up;
  if (millis() - lastBeat > 15000) {
    lastBeat = millis();
    Serial.printf("CAM: alive, wifi %s ch %d, heap %u\n", up ? "up" : "down", WiFi.channel(), ESP.getFreeHeap());
  }
  server.handleClient();
  delay(5);
}
