#include "config_page.h"
#include "charging_mode.h"
#include "frame_clock.h"
#include "wifi_diagnostics.h"

#include "liquid.h"
#include "orientation.h"
#include "route_flights.h"
#include "standalone_network.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Arduino_GFX_Library.h>
#include "route_view.h"
#include <ESPmDNS.h>
#include <Preferences.h>
#include <SensorQMI8658.hpp>
#include <TouchDrvCSTXXX.hpp>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <Wire.h>
#include <XPowersLib.h>

constexpr int W = 480, H = 24;
// Leave 5px of headroom at full quota; keep the physics and volume solver intact.
constexpr float kLiquidMaxFill = (480.f - 5) / 480;
constexpr char VERSION[] = "0.3.35";
Arduino_ESP32QSPI bus(12, 38, 4, 5, 6, 7, false);
Arduino_CO5300 display(&bus, 39, 0, false, 480, 480, 0, 0, 0, 0);
class StripCanvas : public Arduino_Canvas {
public:
  StripCanvas() : Arduino_Canvas(W, H, nullptr) {}
  // Arduino GFX 1.5.9 custom fonts omit the lower clipping bound.
  // Strip rendering deliberately uses negative glyph Y coordinates.
  void writePixelPreclipped(int16_t x, int16_t y, uint16_t color) override {
    if (x >= 0 && x < W && y >= 0 && y < H)
      _framebuffer[y * W + x] = color;
  }
  bool begin(int32_t = GFX_NOT_DEFINED) override {
    _framebuffer = (uint16_t *)heap_caps_malloc(W * H * 2, MALLOC_CAP_INTERNAL |
                                                               MALLOC_CAP_DMA);
    return _framebuffer;
  }
};
StripCanvas canvases[2];
class OverlayCanvas : public Arduino_Canvas {
public:
  OverlayCanvas():Arduino_Canvas(480,480,nullptr) {}
  bool begin(int32_t = GFX_NOT_DEFINED) override {
    _framebuffer=(uint16_t*)heap_caps_malloc(480*480*2,MALLOC_CAP_SPIRAM);
    uiAlpha=(uint8_t*)heap_caps_malloc(480*480,MALLOC_CAP_SPIRAM);
    if(!_framebuffer||!uiAlpha) return false;
    std::fill(_framebuffer,_framebuffer+480*480,(uint16_t)0x0001);
    memset(uiAlpha,255,480*480);
    for(int r=0;r<480;r++) {uiLo[r]=480; uiHi[r]=0;}
    return true;
  }
  // Record drawn spans; coordinates here are pre-rotation content space.
  void writePixelPreclipped(int16_t x,int16_t y,uint16_t color) override {
    uiMark(x,y,1,1); Arduino_Canvas::writePixelPreclipped(x,y,color);
  }
  void writeFastVLine(int16_t x,int16_t y,int16_t h,uint16_t color) override {
    uiMark(x,h<0?y+h+1:y,1,abs(h)); Arduino_Canvas::writeFastVLine(x,y,h,color);
  }
  void writeFastHLine(int16_t x,int16_t y,int16_t w,uint16_t color) override {
    uiMark(w<0?x+w+1:x,y,abs(w),1); Arduino_Canvas::writeFastHLine(x,y,w,color);
  }
  void writeFillRectPreclipped(int16_t x,int16_t y,int16_t w,int16_t h,uint16_t color) override {
    uiMark(x,y,w,h); Arduino_Canvas::writeFillRectPreclipped(x,y,w,h,color);
  }
};
OverlayCanvas overlay;
struct Transfer {
  int index, y;
};
QueueHandle_t freeBuffers, transfers;
TaskHandle_t drawingTask;
volatile int requestedBrightness = 179;
volatile bool requestedOff = false;
volatile uint32_t transferUs = 0;
void transferTask(void *) {
  if (!display.begin(80000000)) {
    while (true)
      delay(1000);
  }
  bus.writeC8D8(0x36, 0xA0);
  xTaskNotifyGive(drawingTask);
  int brightness = -1;
  bool off = false;
  for (;;) {
    Transfer t;
    bool transfer = xQueueReceive(transfers, &t, pdMS_TO_TICKS(20)) == pdTRUE;
    if (off != requestedOff) {
      off = requestedOff;
      if (off)
        display.displayOff();
      else
        display.displayOn();
    }
    if (brightness != requestedBrightness) {
      brightness = requestedBrightness;
      display.setBrightness(brightness);
    }
    if (!transfer)
      continue;
    uint32_t start = micros();
    display.draw16bitRGBBitmap(0, t.y, canvases[t.index].getFramebuffer(), W,
                               H);
    transferUs += micros() - start;
    xQueueSend(freeBuffers, &t.index, portMAX_DELAY);
    if (t.y == 480 - H)
      xTaskNotifyGive(drawingTask);
  }
}
SensorQMI8658 imu;
TouchDrvCST92xx touch;
XPowersAXP2101 pmu;
Preferences prefs;
WebServer web(80);
liquid::Slosh fluid;
liquid::Motion motion;
DynamicJsonDocument data(24576);
appearance::Brand liquidTheme = appearance::Brand::Codex;
bool imuOK = false, gyroOK = false, pmuOK = false, otaActive = false,
     otaFailed = false;
enum class OtaStage { Receiving, Verifying, Restarting, Failed };
OtaStage otaStage = OtaStage::Receiving;
size_t otaBytes = 0, otaSize = 0;
uint32_t otaNoticeUntil = 0;
void renderOTA(bool force = false);
float target = 0, fill = 0, viscosity = .45f, fps = 0;
float sampleX = 0, sampleY = 0, sampleZ = 0, sampleGyroZ = NAN;
uint32_t motionSampleAt = 0, motionSampleSequence = 0;
int screen = 1, rotation = 0;
OrientationTransition orientation;
FrameClock frameClock;
uint32_t lastStep = 0, lastSample = 0, lastReport = 0,
         frames = 0, lastState = 0, lastPmu = 0, lastMotion = 0;
// Palette is indexed by depth below the surface in quarter pixels.
constexpr int kPalette = 1800, kSurfaceIndex = 32;
String key, ssid, password, line;
uint16_t palette[kPalette];
bool prevKey = false, keyLongHandled = false;
uint32_t keyTime = 0;
ChargingMode chargingMode;
struct Flight {
  String key, kind, target, request;
  bool failed;
  uint32_t start;
};
std::vector<Flight> flights;
std::vector<String> seen;
DeviceConfig config;
DataAdapter adapter;
String adminCode, setupSSID;
bool touchOK = false, screenOff = false, dimmed = false, dirty = true;
bool usbPower = false, batteryPresent = false, charging = false,
     chargeDone = false;
bool setupMode = false, networkBusy = false, wifiPending = false;
WifiDiagnostics wifiDiagnostics;
struct WifiEvent { arduino_event_id_t id; uint8_t reason; };
QueueHandle_t wifiEvents = nullptr;
bool wifiScanPending = false, wifiScanning = false;
bool wifiScanStarted = false, wifiScanReconnect = false;
bool wifiScanDone = false;
bool wifiScanDiagnostic = true, wifiScanDisconnected = false;
String wifiNetworksJSON = "{\"state\":\"idle\",\"networks\":[]}";
int wifiScanResult = WIFI_SCAN_RUNNING;
const char *wifiScanError = "";
bool wifiWeakSecurity = false;
uint32_t wifiScanAt = 0;
int batteryPercent = -1, batteryMv = 0, previewBrightness = -1;
String previewSource;
uint32_t setupStarted = 0, lastActivity = 0, lastPowerRead = 0, lowSince = 0;
uint32_t configRevision = 1, due[3] = {}, channelTime[3] = {}, previewUntil = 0;
uint32_t noticeUntil = 0;
bool channelOK[3] = {};
String channelError[3], quotaNotice, routeMode;
bool identityBusy=false;
int identityHttp=0;
uint32_t identityMatches=0, backgroundFiltered=0;
uint32_t pollInterval = 10000, totalFrames = 0;
int pollCursor = 0;
void userActivity(bool chargingInteraction = false);
void startSetup();
void networkIO();
void powerIO();
void updateUsbPower(bool usb);
void setupStandaloneWeb();
bool saveStandalone(JsonDocument &d, String &error);
void updatePalette() {
  auto next = appearance::liquidTheme(config.liquidTheme.c_str(), config.provider.c_str());
  if (liquidTheme != next) {
    liquidTheme = next;
    dirty = true;
  }
}
// Colour at depth d px below the surface (negative: above it).
static void shade(float d, float rgb[3]) {
  if (liquidTheme == appearance::Brand::Codex) {
    // Keep the bright blue rim narrow so white text stays legible across it.
    if (d < 0) {
      float glow = liquid::clamp(1 + d / 4, 0, 1);
      rgb[0] = 16 + glow * 39;
      rgb[1] = 21 + glow * 69;
      rgb[2] = 46 + glow * 126;
    } else if (d < 2) {
      rgb[0] = 128; rgb[1] = 199; rgb[2] = 255;
    } else {
      // Sapphire at the surface, violet at 100 px, deep indigo at 430 px.
      float top = liquid::clamp(d / 100, 0, 1);
      float depth = liquid::clamp((d - 100) / 330, 0, 1);
      rgb[0] = 59 - 2 * top - 34 * depth + (d < 12 ? 14 : 0);
      rgb[1] = 89 - 37 * top - 30 * depth + (d < 12 ? 20 : 0);
      rgb[2] = 197 - 25 * top - 98 * depth + (d < 12 ? 9 : 0);
    }
    return;
  }
  bool orange = liquidTheme == appearance::Brand::Claude;
  bool blue = liquidTheme == appearance::Brand::Gemini;
  float r = orange?36:blue?25:65, g = orange?33:blue?33:65, b = orange?38:blue?49:65;
  if (d < 0) {
    float glow = liquid::clamp(1 + d / 4, 0, 1);
    r += glow * 55;
    g += glow * 52;
    b += glow * 45;
  } else if (blue) {
    float t = liquid::clamp(d / 430, 0, 1);
    r = 49 - 33 * t;
    g = 134 - 90 * t;
    b = 255 - 145 * t;
  } else if (orange) {
    float t = liquid::clamp(d / 430, 0, 1);
    r = 249 - 121 * t;
    g = 172 - 112 * t;
    b = 112 - 75 * t;
  } else {
    float t = liquid::clamp(d / 150, 0, 1);
    r = g = b = 105 - 90 * sqrtf(t);
  }
  if (d >= 0 && d < 2) {
    r = blue ? 205 : 245;
    g = blue ? 230 : 240;
    b = orange ? 205 : 245;
  } else if (d >= 2 && d < 12) {
    r += 18;
    g += 18;
    b += 18;
  }
  rgb[0] = r; rgb[1] = g; rgb[2] = b;
}
void makePalette() {
  // Box-filter each quarter-pixel entry over one pixel: antialiased surface.
  for (int i = 0; i < kPalette; i++) {
    float sum[3] = {}, rgb[3];
    for (int k = 0; k < 8; k++) {
      shade((i - kSurfaceIndex) / 4.f + (k + .5f) / 8 - .5f, rgb);
      for (int j = 0; j < 3; j++) sum[j] += rgb[j];
    }
    palette[i] = display.color565(std::min(255, (int)(sum[0] / 8 + .5f)),
                                  std::min(255, (int)(sum[1] / 8 + .5f)),
                                  std::min(255, (int)(sum[2] / 8 + .5f)));
  }
}
void selectScreen(int n) {
  if (n < 1 || n > 3)
    return;
  userActivity();
  setupMode = false;
  if (screen != n) {
    screen = n;
    prefs.putUChar("screen", n);
  }
  dirty = true;
}
wifi_auth_mode_t minimumWifiAuth() {
  return config.wifiCompatibility ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_WPA2_PSK;
}
const char *wifiError() {
  if (wifiDiagnostics.phase != WifiDiagnostics::Phase::Failed)
    return "";
  if (wifiDiagnostics.timedOut)
    return wifiDiagnostics.associated ? "已连接热点，但获取 IP 超时，请检查路由器 DHCP"
                                      : "连接超时，请检查热点、信号和安全设置";
  switch (wifiDiagnostics.reason) {
  case WIFI_REASON_NO_AP_FOUND:
    return wifiWeakSecurity
        ? (config.wifiCompatibility
            ? "热点加密方式低于 WPA，请使用支持 WPA 或 WPA2 的热点"
            : "热点加密方式低于 WPA2，可在配置页开启兼容模式以连接 WPA 热点")
        : "未找到符合连接条件的 2.4 GHz 热点，请检查名称、信号和加密方式";
  case WIFI_REASON_AUTH_FAIL: return "认证失败，请检查密码和路由器访问限制";
  case WIFI_REASON_AUTH_EXPIRE: return "认证超时，请检查信号和路由器安全设置";
  case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case WIFI_REASON_HANDSHAKE_TIMEOUT: return "密钥握手超时，请检查密码、信号和加密兼容性";
  case WIFI_REASON_ASSOC_TOOMANY: return "热点连接数已满";
  case WIFI_REASON_ASSOC_FAIL: return "热点关联失败，请检查路由器访问限制和兼容性";
  case WIFI_REASON_BEACON_TIMEOUT: return "热点信号丢失";
  default: return "Wi-Fi 连接断开，请检查热点和路由器设置";
  }
}
const char *wifiAuthName(wifi_auth_mode_t auth) {
  switch (auth) {
  case WIFI_AUTH_OPEN: return "Open";
  case WIFI_AUTH_WEP: return "WEP";
  case WIFI_AUTH_WPA_PSK: return "WPA-Personal";
  case WIFI_AUTH_WPA2_PSK: return "WPA2-Personal";
  case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2-Personal";
  case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
  case WIFI_AUTH_WPA3_PSK: return "WPA3-Personal";
  case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3-Personal";
  default: return "Other";
  }
}
void wifiLog(const char *event) {
  StaticJsonDocument<768> d;
  d["type"] = "wifi_event";
  d["event"] = event;
  d["uptimeMs"] = millis();
  d["ssid"] = ssid;
  d["wifiCompatibility"] = config.wifiCompatibility;
  d["wifi"] = wifiDiagnostics.state();
  d["wlStatus"] = int(WiFi.status());
  d["reason"] = wifiDiagnostics.reason;
  d["reasonName"] = wifiDiagnostics.reason
      ? WiFi.disconnectReasonName(wifi_err_reason_t(wifiDiagnostics.reason)) : "";
  d["error"] = wifiError();
  if (WiFi.status() == WL_CONNECTED) {
    d["ip"] = WiFi.localIP().toString();
    d["rssi"] = WiFi.RSSI();
    d["channel"] = WiFi.channel();
  }
  serializeJson(d, Serial);
  Serial.println();
}
void wifiIO() {
  WifiEvent event;
  while (xQueueReceive(wifiEvents, &event, 0) == pdTRUE) {
    switch (event.id) {
    case ARDUINO_EVENT_WIFI_SCAN_DONE:
      if (wifiScanning) {
        wifiScanDone = true;
        wifiScanResult = event.reason ? WIFI_SCAN_FAILED : WiFi.scanComplete();
        if (event.reason) wifiScanError = "Scan aborted by Wi-Fi driver";
      }
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      wifiDiagnostics.associated = true;
      wifiLog("associated");
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      wifiDiagnostics.connected();
      wifiLog("got_ip");
      break;
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      wifiDiagnostics.begin(millis());
      wifiDiagnostics.associated = true;
      wifiLog("lost_ip");
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      // WiFi.disconnect() during an explicit retry is not an AP failure.
      if (event.reason == WIFI_REASON_ASSOC_LEAVE &&
          (wifiScanning || wifiDiagnostics.phase == WifiDiagnostics::Phase::Connecting))
        break;
      wifiDiagnostics.disconnected(event.reason);
      wifiLog("disconnected");
      break;
    default: break;
    }
  }
  if (wifiDiagnostics.poll(millis(), WiFi.status() == WL_CONNECTED))
    wifiLog("timeout");
  if (wifiScanPending && !wifiScanning && !networkBusy && !otaActive) {
    wifiScanPending = false;
    // Keep the configuration page reachable when already connected. When
    // offline, pause automatic connection attempts so the SDK can scan.
    wifiScanDisconnected = wifiScanDiagnostic || WiFi.status() != WL_CONNECTED;
    wifiScanReconnect = WiFi.getAutoReconnect();
    WiFi.setAutoReconnect(false);
    wifiScanning = true;
    wifiScanStarted = false;
    wifiScanDone = false;
    wifiScanResult = WIFI_SCAN_RUNNING;
    wifiScanError = "";
    wifiScanAt = millis();
    if (wifiScanDisconnected) WiFi.disconnect();
    wifiLog("scan_begin");
  }
  if (!wifiScanning) return;
  if (!wifiScanStarted) {
    if (millis() - wifiScanAt < 150) return;
    // Zero-initialize all SDK scan fields and wait for SCAN_DONE ourselves;
    // Arduino's fixed scan timer can expire before a full channel scan ends.
    wifi_scan_config_t scan{};
    scan.show_hidden = true;
    scan.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    scan.scan_time.active.min = 100;
    scan.scan_time.active.max = 300;
    esp_err_t result = esp_wifi_scan_start(&scan, false);
    wifiScanStarted = true;
    if (result != ESP_OK) {
      wifiScanDone = true;
      wifiScanResult = WIFI_SCAN_FAILED;
      wifiScanError = esp_err_to_name(result);
    }
  }
  if (!wifiScanDone) {
    if (millis() - wifiScanAt < 20000) return;
    esp_wifi_scan_stop();
    wifiScanResult = WIFI_SCAN_FAILED;
    wifiScanError = "Scan timed out";
  }
  int count = wifiScanResult;
  DynamicJsonDocument d(4096);
  d["type"] = "wifi_scan";
  d["ssid"] = ssid;
  d["count"] = count;
  d["error"] = wifiScanError;
  d["minimumAuth"] = password.length() ? int(minimumWifiAuth()) : int(WIFI_AUTH_OPEN);
  bool found = false, meetsMinimum = false;
  auto matches = d.createNestedArray("matches");
  for (int i = 0; i < count; ++i) {
    if (WiFi.SSID(i) != ssid) continue;
    found = true;
    auto auth = WiFi.encryptionType(i);
    bool allowed = !password.length() || auth >= minimumWifiAuth();
    meetsMinimum |= allowed;
    auto row = matches.createNestedObject();
    row["rssi"] = WiFi.RSSI(i);
    row["channel"] = WiFi.channel(i);
    row["auth"] = int(auth);
    row["authName"] = wifiAuthName(auth);
    row["meetsMinimumAuth"] = allowed;
    row["bssid"] = WiFi.BSSIDstr(i);
  }
  if (count >= 0) wifiWeakSecurity = found && !meetsMinimum;
  d["securityMismatch"] = wifiWeakSecurity;
  serializeJson(d, Serial);
  Serial.println();
  DynamicJsonDocument networks(16384);
  networks["state"] = count < 0 ? "failed" : "done";
  networks["error"] = count < 0 ? "扫描失败，请重试或手动输入网络名称" : "";
  auto rows = networks.createNestedArray("networks");
  std::vector<int> order;
  for (int i = 0; i < count; ++i) order.push_back(i);
  std::sort(order.begin(), order.end(), [](int a, int b) {
    return WiFi.RSSI(a) > WiFi.RSSI(b);
  });
  std::vector<String> names;
  for (int i : order) {
    String name = WiFi.SSID(i);
    if (!name.length() || std::find(names.begin(), names.end(), name) != names.end())
      continue;
    if (names.size() == 64) break;
    names.push_back(name);
    auto row = rows.createNestedObject();
    row["ssid"] = name;
    row["rssi"] = WiFi.RSSI(i);
    row["authName"] = wifiAuthName(WiFi.encryptionType(i));
  }
  wifiNetworksJSON = "";
  serializeJson(networks, wifiNetworksJSON);
  WiFi.scanDelete();
  wifiScanning = false;
  WiFi.setAutoReconnect(wifiScanReconnect);
  if (wifiScanDisconnected && ssid.length()) {
    WiFi.setMinSecurity(minimumWifiAuth());
    WiFi.begin(ssid.c_str(), password.c_str());
  }
}
void status(JsonObject s) {
  s["type"] = "status";
  s["version"] = VERSION;
  s["screen"] = screen;
  s["fps"] = fps;
  s["ip"] =
      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "0.0.0.0";
  s["wifi"] = wifiDiagnostics.state();
  s["wifiError"] = wifiError();
  s["wifiReason"] = wifiDiagnostics.reason;
  s["wifiReasonName"] = wifiDiagnostics.reason
      ? WiFi.disconnectReasonName(wifi_err_reason_t(wifiDiagnostics.reason)) : "";
  s["wifiStatus"] = int(WiFi.status());
  s["wifiCompatibility"] = config.wifiCompatibility;
  s["ssid"] = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : ssid;
  s["routeFlights"] = flights.size();
  s["routeAttempt"] = data["route"]["attempt"];
  s["routeTtftMs"] = data["route"]["ttft_ms"];
  s["routeMs"] = data["route"]["ms"];
  // Never put the actual account in serial diagnostics or /api/status.
  s["identityHttp"] = identityHttp;
  s["identityMatches"] = identityMatches;
  s["backgroundFiltered"] = backgroundFiltered;
  auto *latest=adapter.identities.latest();
  s["identityReady"] = config.showIdentity && latest && latest->account.length()>0;
  s["routeTargets"] = data["route"]["targets"].size();
  s["paired"] = key.length() > 0;
  s["imu"] = imuOK;
  s["pmu"] = pmuOK;
  s["heap"] = ESP.getFreeHeap();
  s["remaining"] = data["quota"]["remaining"];
  s["provider"] = data["quota"]["provider"];
  s["brightness"] = requestedBrightness;
  s["viscosity"] = viscosity;
  s["standalone"] = true;
  s["routeMode"] = routeMode;
  s["touch"] = touchOK;
  s["usb"] = usbPower;
  s["battery"] = batteryPresent;
  s["charging"] = charging;
  s["chargingMode"] = chargingMode.active;
  s["chargeDone"] = chargeDone;
  s["batteryPercent"] = nullptr;
  if (batteryPresent && batteryPercent >= 0 && batteryPercent <= 100)
    s["batteryPercent"] = batteryPercent;
  s["batteryMv"] = batteryPresent ? batteryMv : 0;
  s["display"] = screenOff ? "off" : dimmed ? "dim" : "on";
  s["idleSeconds"] = (millis() - lastActivity) / 1000;
  s["renderedFrames"] = totalFrames;
  s["pollMs"] = pollInterval;
  s["setup"] = setupMode;
  if (pmuOK) {
    s["chargeVoltageCode"] = pmu.getChargeTargetVoltage();
    s["chargeCurrentCode"] = pmu.getChargerConstantCurr();
  }
  auto channels = s.createNestedArray("channels");
  for (int i = 0; i < 3; i++) {
    auto c = channels.createNestedObject();
    c["ok"] = channelOK[i];
    c["error"] = channelError[i];
    c["age"] = nullptr;
    if (channelTime[i])
      c["age"] = (millis() - channelTime[i]) / 1000;
  }
}
void serialStatus() {
  StaticJsonDocument<3072> d;
  status(d.to<JsonObject>());
  serializeJson(d, Serial);
  Serial.println();
}
bool command(JsonDocument &d, bool usb, String &error) {
  String op = d["op"] | "";
  if (op == "pair") {
    String v = d["token"] | "";
    if (!usb || v.length() != 48) {
      error = "Invalid pairing";
      return false;
    }
    if (v != key) {
      key = v;
      prefs.putString("key", key);
    }
    return true;
  }
  if (op == "standalone")
    return saveStandalone(d, error);
  if (op == "wake") {
    userActivity();
    return true;
  }
  if (op == "ping")
    return true;
  if (usb && op == "wifi_scan") {
    if (!wifiScanning && !wifiScanPending) {
      wifiScanDiagnostic = true;
      wifiScanPending = true;
    }
    return true;
  }
  if (usb && op == "wifi_retry") {
    if (!ssid.length()) { error = "Wi-Fi not configured"; return false; }
    wifiPending = true;
    return true;
  }
  if (op == "config") {
    error = "Use the device /config page for standalone settings";
    return false;
  }
  if (op == "wifi") {
    String s = d["ssid"] | "", p = d["password"] | "";
    if (!s.length() || s.length() > 32 || p.length() > 63 ||
        (p.length() && p.length() < 8)) {
      error = "Invalid Wi-Fi";
      return false;
    }
    ssid = s;
    password = p;
    wifiWeakSecurity = false;
    prefs.putString("ssid", s);
    prefs.putString("password", p);
    wifiPending = true;
    userActivity();
    return true;
  }
  if (op == "state") {
    error = "Standalone firmware reads Magpie directly";
    return false;
  }
  error = "Unknown operation";
  return false;
}
bool authorized() {
  String supplied = web.header("X-Magpie-Key");
  return (key.length() && supplied == key) ||
         (adminCode.length() && supplied == adminCode);
}
void setupWeb() {
  const char *headers[] = {"X-Magpie-Key", "X-Firmware-Size"};
  web.collectHeaders(headers, 2);
  web.on("/command", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    DynamicJsonDocument d(28672), reply(3072);
    String error;
    bool ok = !deserializeJson(d, web.arg("plain")) && command(d, false, error);
    reply["ok"] = ok;
    reply["error"] = error;
    status(reply.createNestedObject("status"));
    String body;
    serializeJson(reply, body);
    web.send(ok ? 200 : 400, "application/json", body);
  });
  web.on(
      "/update", HTTP_POST,
      []() {
        if (!authorized()) {
          web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
          return;
        }
        bool ok = otaActive && otaStage == OtaStage::Restarting &&
                  !otaFailed && !Update.hasError();
        otaStage = ok ? OtaStage::Restarting : OtaStage::Failed;
        renderOTA(true);
        web.send(ok ? 200 : 400, "application/json",
                 ok ? "{\"ok\":true}"
                    : "{\"error\":\"Firmware validation/write failed\"}");
        otaActive = false;
        if (ok) {
          delay(1200);
          ESP.restart();
        } else {
          otaNoticeUntil = millis() + 6000;
          dirty = true;
        }
      },
      []() {
        if (!authorized())
          return;
        HTTPUpload &u = web.upload();
        if (u.status == UPLOAD_FILE_START) {
          otaActive = true;
          otaStage = OtaStage::Receiving;
          otaBytes = 0;
          otaSize = std::max(0L, web.header("X-Firmware-Size").toInt());
          otaNoticeUntil = 0;
          userActivity();
          renderOTA(true);
          otaFailed = !Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
          if (otaFailed) {
            otaStage = OtaStage::Failed;
            renderOTA(true);
          }
        } else if (u.status == UPLOAD_FILE_WRITE && !otaFailed) {
          if (Update.write(u.buf, u.currentSize) != u.currentSize) {
            otaFailed = true;
            otaStage = OtaStage::Failed;
            renderOTA(true);
          } else
            otaBytes += u.currentSize;
          renderOTA();
        } else if (u.status == UPLOAD_FILE_END) {
          otaStage = OtaStage::Verifying;
          renderOTA(true);
          if (otaSize && otaBytes != otaSize)
            otaFailed = true;
          if (!otaFailed && !Update.end(true))
            otaFailed = true;
          if (otaFailed)
            Update.abort();
          otaStage = otaFailed ? OtaStage::Failed : OtaStage::Restarting;
        } else if (u.status == UPLOAD_FILE_ABORTED) {
          Update.abort();
          otaFailed = true;
          otaActive = false;
          otaStage = OtaStage::Failed;
          otaNoticeUntil = millis() + 6000;
          renderOTA(true);
          dirty = true;
        }
      });
  setupStandaloneWeb();
  web.begin();
}
void io() {
  web.handleClient();
  int budget = 32768;
  while (Serial.available() && budget-- > 0) {
    char c = Serial.read();
    if (c == '\n') {
      DynamicJsonDocument d(28672);
      String error;
      bool parsed = !deserializeJson(d, line);
      line = "";
      bool ok = parsed && command(d, true, error);
      StaticJsonDocument<256> reply;
      reply["id"] = d["id"];
      reply["ok"] = ok;
      reply["error"] = parsed ? error : "Invalid JSON";
      serializeJson(reply, Serial);
      Serial.println();
    } else if (line.length() < 32768)
      line += c;
    else
      line = "";
  }
  uint32_t now = millis();
  bool b = digitalRead(0) == LOW, k = digitalRead(18) == LOW;
  auto bootAction = chargingMode.boot(b, now, usbPower, screenOff);
  if (bootAction == ChargingMode::BootAction::ShortPress) {
    selectScreen(1);
  } else if (bootAction != ChargingMode::BootAction::None) {
    userActivity(true);
    if (bootAction == ChargingMode::BootAction::Enter)
      setupMode = false;
    dirty = true;
  }
  if (k && !prevKey && now - keyTime > 150) {
    if (chargingMode.exit()) {
      keyLongHandled = true; // Consume the whole exit press, including its hold.
      userActivity();
      dirty = true;
    } else if (screenOff)
      userActivity();
    else
      selectScreen(3);
    keyTime = now;
  }
  if (!k)
    keyLongHandled = false;
  if (k && now - keyTime >= 3000 && !keyLongHandled) {
    keyLongHandled = true;
    startSetup();
  }
  prevKey = k;
  if (pmuOK && now - lastPmu >= 50) {
    lastPmu = now;
    pmu.getIrqStatus();
    if (pmu.isVbusInsertIrq() || pmu.isVbusRemoveIrq())
      updateUsbPower(pmu.isVbusIn());
    if (pmu.isPekeyShortPressIrq()) {
      if (chargingMode.exit()) {
        userActivity();
        dirty = true;
      } else if (screenOff)
        userActivity();
      else
        selectScreen(2);
    }
    pmu.clearIrqStatus();
  }
  static uint32_t lastTouch = 0;
  if (touchOK && now - lastTouch >= 80 && digitalRead(11) == LOW) {
    lastTouch = now;
    int16_t x[5], y[5];
    if (touch.getPoint(x, y, 5) > 0)
      userActivity(true);
  }
  if (wifiPending && !networkBusy) {
    if (!wifiScanning) {
      wifiPending = false;
      wifiDiagnostics.begin(now);
      WiFi.disconnect();
      WiFi.setMinSecurity(minimumWifiAuth());
      WiFi.begin(ssid.c_str(), password.c_str());
      wifiLog("begin");
      adapter.reset();
      for (auto &t : due)
        t = 0;
    }
  }
  if (setupStarted && now - setupStarted >= 600000) {
    setupStarted = 0;
    setupMode = false;
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    dirty = true;
  }
  wifiIO();
  networkIO();
  powerIO();
  if (now - lastReport >= 2000) {
    fps = frames * 1000.f / (now - lastReport);
    frames = 0;
    lastReport = now;
    serialStatus();
  }
}
void text(Arduino_Canvas &c, int x, int y, const String &s, int size=2, uint16_t color=0xffff) {
  const UiFont &f=size==1?uiFont18:size==2?uiFont22:uiFont28;
  uiText(c,x,y+f.size,s,f,color,448-x);
}
// WebServer receives the upload inside handleClient(), so paint from its
// callbacks rather than waiting for the regular rendering loop.
void renderOTA(bool force) {
  static uint32_t lastPaint = 0;
  uint32_t now = millis();
  if (!force && now - lastPaint < 250) return;
  lastPaint = now;
  requestedOff = false;
  screenOff = false;
  requestedBrightness = std::min(128, usbPower ? config.power.usbBrightness
                                             : config.power.batteryBrightness);
  constexpr uint16_t bg = 0x0861, green = 0xb6d3, muted = 0x8cf1;
  bool failed = otaStage == OtaStage::Failed;
  uint16_t accent = failed ? 0xf4ca : green;
  uiClear(overlay.getFramebuffer());
  uiRotation = rotation;
  overlay.setRotation(rotation);
  centered(overlay, 240, 76, "MAGPIE / SCREEN", uiFont18, muted);
  icon(overlay, 224, 110, icon_magpie32);
  centered(overlay, 240, 192, failed ? "UPDATE FAILED" : "FIRMWARE UPDATE", uiFont28, accent);
  String stage = otaStage == OtaStage::Verifying ? "Verifying firmware"
               : otaStage == OtaStage::Restarting ? "Complete / restarting"
               : failed ? "Please retry from /config" : "Receiving firmware";
  centered(overlay, 240, 234, stage, uiFont22, 0xffff);
  bool complete = otaStage == OtaStage::Restarting;
  int percent = complete ? 100 : otaSize ? std::min(size_t(99), otaBytes * 100 / otaSize) : 0;
  String amount = complete || otaSize ? String(percent) + "%" : String(otaBytes / 1024) + " KB";
  centered(overlay, 240, 291, amount, uiFont28, accent);
  overlay.fillRoundRect(48, 314, 384, 10, 5, 0x2965);
  int width = complete || otaSize ? 384 * percent / 100 : 48;
  int left = complete || otaSize ? 48 : 48 + (otaBytes / 4096 % 7) * 48;
  if (width > 0) overlay.fillRoundRect(left, 314, width, 10, std::min(5, width / 2), accent);
  centered(overlay, 240, 375, failed ? "Current firmware retained" : "Keep power connected", uiFont18, muted);
  centered(overlay, 240, 407, String("Installed v") + VERSION, uiFont18, muted);
  const uint16_t *ui = overlay.getFramebuffer();
  for (int sy = 0; sy < 480; sy += H) {
    int index;
    xQueueReceive(freeBuffers, &index, portMAX_DELAY);
    uint16_t *pixels = canvases[index].getFramebuffer();
    for (int i = 0; i < W * H; ++i) {
      int source = sy * W + i;
      pixels[i] = ui[source] == 0x0001 ? bg : blend565(ui[source], bg, uiAlpha[source]);
    }
    Transfer t{index, sy};
    xQueueSend(transfers, &t, portMAX_DELAY);
  }
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}
String value(JsonVariant v) { return v.isNull()?"--":v.as<String>(); }
void drawUI(Arduino_Canvas &c,int) {
  constexpr uint16_t muted=0x9cd3, green=0xaeea;
  if(chargingMode.active) {
    String label=batteryPresent && batteryPercent>=0 && batteryPercent<=100
                     ? String(batteryPercent)+"%" : "--%";
    auto bounds=inkBounds(label,uiFont88);
    uiText(c,240-(bounds.left+bounds.right)/2,
           240-(bounds.top+bounds.bottom)/2,label,uiFont88);
    return;
  }
  if(setupMode) {
    uiText(c,32,80,"DEVICE SETUP",uiFont28);
    text(c,32,110,"Connect Wi-Fi / open in browser",1);
    text(c,32,160,setupSSID,2);
    text(c,32,205,"Wi-Fi password / access code:",1);
    text(c,32,240,adminCode,3);
    text(c,32,300,"192.168.4.1/config",2);
    text(c,32,340,WiFi.localIP().toString()+"/config",2);
    text(c,32,400,"Press a key to return",2); return;
  }
  if(screen==1) {
    String p=data["quota"]["provider"]|"MAGPIE", name=p; name.toUpperCase();
    int w=textWidth(name,uiFont22), left=240-(w+44)/2;
    String iconProvider = config.quotaIcon == "auto" ? p : config.quotaIcon;
    auto brand=appearance::brand(iconProvider.c_str());
    if (brand==appearance::Brand::Codex)
      icon(c,left-3,145,routeCodex);
    else
      icon(c,left,148,providerIcon(iconProvider),brand!=appearance::Brand::Gemini);
    const uint16_t secondary=liquidTheme==appearance::Brand::Codex ? 0xe77f : muted;
    uiText(c,left+44,173,name,uiFont22);
    bool known=!data["quota"]["remaining"].isNull();
    float n=data["quota"]["remaining"]|0.f;
    String amount=known?String(n,n==floorf(n)?0:1):"--";
    int nw=textWidth(amount,uiFont88), total=nw+(known?36:0);
    uiText(c,240-total/2,278,amount,uiFont88);
    if(known) uiText(c,240-total/2+nw+8,278,"%",uiFont28,secondary);
    String caption=known?"剩余额度":"数据不可用", window=data["quota"]["window"]|"";
    quotaCaption(c,240,305,caption,known?window:String(""),secondary);
    if(noticeUntil&&(int32_t)(noticeUntil-millis())>0) centered(c,240,362,quotaNotice,uiFont18,green);
    return;
  }
  if (screen==2) {
    route_view::draw(c,data["route"].as<JsonObjectConst>(),flights,channelOK[2],
                     config.routeLight,config.showIdentity,millis(),adapter.identities);
    return;
  }
  uiText(c,24,42,"今日概览",uiFont22,green);
  if(screen==3) {
    bool known=batteryPresent && batteryPercent>=0 && batteryPercent<=100;
    bool isCharging=batteryPresent && charging;
    uint16_t color=isCharging ? green : known && batteryPercent<=10 ? 0xfba8 : muted;
    String label=known ? String(batteryPercent)+"%" : "--%";
    auto bounds=inkBounds(label,uiFont18);
    int labelX=400-bounds.right;
    int iconX=labelX+bounds.left-6-30;
    c.drawRoundRect(iconX,29,27,15,2,color);
    c.fillRect(iconX+27,34,3,5,color);
    if(isCharging) {
      c.fillTriangle(iconX+16,31,iconX+9,37,iconX+14,37,color);
      c.fillTriangle(iconX+13,36,iconX+18,36,iconX+11,42,color);
    } else if(known) c.fillRect(iconX+3,32,(21*batteryPercent+50)/100,9,color);
    uiText(c,labelX,44,label,uiFont18,color);
  }
  uiText(c,410,42,channelOK[1]?"实时":"断开",uiFont18,muted);
  c.drawFastHLine(24,57,432,0x3186);
  {
    auto u=data["usage"];
    uiText(c,24,110,value(u["total"]),uiFont42);
    uiText(c,278,106,"Token · 含缓存",uiFont18,muted);
    uiText(c,24,140,"输入 "+value(u["input"])+"  输出 "+value(u["output"])+"  缓存 "+value(u["cache"]),uiFont18,muted,432);
    const char *keys[]={"calls","cost","cacheRate","speed"};
    const char *names[]={"请求","费用估算","缓存命中率","输出速度"};
    for(int i=0;i<4;i++) {
      int x=24+i%2*220,y=158+i/2*90;
      c.drawRoundRect(x,y,212,82,5,0x3186);
      if(i==1) {
        auto bounds=inkBounds(names[i],uiFont18);
        dottedCaption(c,x+12+bounds.left,y+25+(bounds.top+bounds.bottom)/2,names[i],"USD",uiFont18,muted,8);
      } else uiText(c,x+12,y+25,names[i],uiFont18,muted);
      uiText(c,x+12,y+53,value(u[keys[i]]),uiFont28);
      if(i==0) uiText(c,x+12,y+74,"成功 "+value(u["success"]),uiFont18,muted);
      if(i==1&&(u["unpriced"]|0)>0) uiText(c,x+12,y+74,value(u["unpriced"])+" 次未计价",uiFont18,muted,190);
      if(i==2) { c.fillRect(x+12,y+66,188,4,0x2104); String rate=value(u["cacheRate"]); c.fillRect(x+12,y+66,(int)(188*std::min(100.f,rate.toFloat())/100),4,green); }
      if(i==3) uiText(c,x+116,y+53,"token/秒",uiFont18,muted);
    }
    uiText(c,24,360,"供应商",uiFont22); uiText(c,350,360,"输入＋输出",uiFont18,muted);
    int i=0;
    for(JsonObject p:u["providers"].as<JsonArray>()) {
      int y=386+i*27; String name=value(p["name"]); if(name.length()) name.setCharAt(0,toupper(name[0]));
      uiText(c,24,y,name,uiFont18,muted,105);
      c.fillRect(136,y-10,200,6,0x2104); c.fillRect(136,y-10,200*(p["fraction"]|0.f),6,green);
      uiText(c,350,y,value(p["tokens"]),uiFont18,muted,106); if(++i==3) break;
    }
    if(!i) uiText(c,24,391,"暂无供应商用量",uiFont18,muted);
    uiText(c,24,466,u.isNull()?"数据不可用":"今日全部来源",uiFont18,muted);
  }
}
void setup() {
  Serial.setRxBufferSize(32768);
  Serial.begin(115200);
  delay(350);
  Wire.begin(15, 14);
  pinMode(0, INPUT_PULLUP);
  pinMode(18, INPUT_PULLUP);
  prefs.begin("magpie", false);
  key = prefs.getString("key", "");
  ssid = prefs.getString("ssid", "");
  password = prefs.getString("password", "");
  screen = prefs.getUChar("screen", 1);
  adminCode = prefs.getString("admin", "");
  if (adminCode.length() != 12) {
    char code[13];
    snprintf(code, sizeof(code), "%08x%04x", esp_random(),
             unsigned(esp_random() & 0xffff));
    adminCode = code;
    prefs.putString("admin", adminCode);
  }
  DynamicJsonDocument saved(4096);
  String error;
  if (!deserializeJson(saved, prefs.getString("standalone", "{}")))
    parseConfig(saved.as<JsonObject>(), config, error);
  motion.setAccelBias(config.accelBiasXG, config.accelBiasYG);
  motion.setLevelOffsets(config.levelOffset(0), config.levelOffset(1),
                         config.levelOffset(2), config.levelOffset(3));
  target = motion.target;
  setupSSID =
      "Magpie-Screen-" + String((uint32_t)ESP.getEfuseMac() & 0xffff, HEX);
  requestedBrightness = config.power.usbBrightness;
  viscosity = prefs.getFloat("viscosity", .45f);
  for (auto &c : canvases)
    if (!c.begin()) {
      while (true)
        delay(1000);
    }
  if (!overlay.begin()) { while(true) delay(1000); }
  imuOK = imu.begin(Wire, QMI8658_L_SLAVE_ADDRESS, 15, 14);
  if (imuOK) {
    imu.configAccelerometer(SensorQMI8658::ACC_RANGE_4G,
                            SensorQMI8658::ACC_ODR_1000Hz,
                            SensorQMI8658::LPF_MODE_0);
    imu.enableAccelerometer();
    // The gyroscope tells real turns apart from shakes; 1024 dps covers flicks.
    gyroOK = imu.configGyroscope(SensorQMI8658::GYR_RANGE_1024DPS,
                                 SensorQMI8658::GYR_ODR_896_8Hz,
                                 SensorQMI8658::LPF_MODE_0) == 0;
  }
  touch.setPins(40, 11);
  touchOK = touch.begin(Wire, CST92XX_SLAVE_ADDRESS, 15, 14);
  pinMode(11, INPUT_PULLUP);
  pmuOK = pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, 15, 14);
  if (pmuOK) {
    pmu.enableBattDetection();
    pmu.enableBattVoltageMeasure();
    pmu.enableVbusVoltageMeasure();
    // Preserve charge current/voltage: battery capacity alone is not its charge
    // specification.
    pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    pmu.clearIrqStatus();
    pmu.enableIRQ(XPOWERS_AXP2101_PKEY_SHORT_IRQ |
                  XPOWERS_AXP2101_VBUS_INSERT_IRQ |
                  XPOWERS_AXP2101_VBUS_REMOVE_IRQ);
    updateUsbPower(pmu.isVbusIn());
  }
  wifiEvents = xQueueCreate(16, sizeof(WifiEvent));
  if (!wifiEvents) { while (true) delay(1000); }
  WiFi.onEvent([](arduino_event_id_t id, arduino_event_info_t info) {
    if (id != ARDUINO_EVENT_WIFI_SCAN_DONE &&
        id != ARDUINO_EVENT_WIFI_STA_CONNECTED &&
        id != ARDUINO_EVENT_WIFI_STA_DISCONNECTED &&
        id != ARDUINO_EVENT_WIFI_STA_GOT_IP &&
        id != ARDUINO_EVENT_WIFI_STA_LOST_IP) return;
    WifiEvent event{id, uint8_t(id == ARDUINO_EVENT_WIFI_STA_DISCONNECTED
                                  ? info.wifi_sta_disconnected.reason
                                  : id == ARDUINO_EVENT_WIFI_SCAN_DONE
                                      ? info.wifi_scan_done.status : 0)};
    xQueueSend(wifiEvents, &event, 0);
  });
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
  WiFi.setMinSecurity(minimumWifiAuth());
  WiFi.setAutoReconnect(true);
  if (ssid.length()) {
    wifiDiagnostics.begin(millis());
    WiFi.begin(ssid.c_str(), password.c_str());
    wifiLog("begin");
  }
  MDNS.begin("magpie-screen");
  setupWeb();
  updatePalette();
  makePalette();
  freeBuffers = xQueueCreate(2, sizeof(int));
  transfers = xQueueCreate(2, sizeof(Transfer));
  for (int i = 0; i < 2; i++)
    xQueueSend(freeBuffers, &i, 0);
  drawingTask = xTaskGetCurrentTaskHandle();
  xTaskCreatePinnedToCore(transferTask, "display", 8192, nullptr, 2, nullptr,
                          0);
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  lastStep = lastSample = micros();
  frameClock.lastTick = lastStep;
  lastReport = millis();
  lastActivity = millis();
  pollJobs = xQueueCreate(1, sizeof(PollJob *));
  pollResults = xQueueCreate(1, sizeof(PollResult *));
  identityJobs=xQueueCreate(1,sizeof(IdentityJob *));
  identityResults=xQueueCreate(1,sizeof(IdentityJob *));
  if (!identityJobs || !identityResults ||
      xTaskCreatePinnedToCore(identityTask,"route-account",10240,nullptr,1,nullptr,0)!=pdPASS)
    identityJobs=nullptr;
  xTaskCreatePinnedToCore(networkTask, "magpie-http", 12288, nullptr, 1,
                          nullptr, 0);
  if (!ssid.length())
    startSetup();
  serialStatus();
}
// Packed RGB565 lanes blend all channels with one multiply (5-bit alpha).
static inline uint16_t blendFast(uint32_t fg, uint32_t bg, uint32_t a) {
  fg = (fg | fg << 16) & 0x07e0f81f;
  bg = (bg | bg << 16) & 0x07e0f81f;
  bg += (fg - bg) * ((a + 4) >> 3) >> 5;
  bg &= 0x07e0f81f;
  return bg | bg >> 16;
}
// Accelerometer runs independently of rendering so the liquid sees shakes.
void sampleMotion(uint32_t now) {
  if (!imuOK || now - lastSample < (screenOff ? 33333u : 10000u))
    return;
  float dt = (now - lastSample) / 1000000.f, x, y, z;
  lastSample = now;
  if (!imu.getAccelerometer(x, y, z))
    return;
  // Gyroscope only runs while the liquid is on screen, to save power.
  if (gyroOK && screenOff == imu.isEnableGyroscope())
    screenOff ? imu.disableGyroscope() : imu.enableGyroscope();
  float gx, gy, gz, rate = NAN;
  if (gyroOK && !screenOff && imu.getGyroscope(gx, gy, gz))
    rate = gz * liquid::kPi / 180;
  sampleX = x;
  sampleY = y;
  sampleZ = z;
  sampleGyroZ = rate;
  motionSampleAt = millis();
  ++motionSampleSequence;
  static float bx = 0, by = 0, bz = 0;
  static bool have = false;
  float distance =
      (x - bx) * (x - bx) + (y - by) * (y - by) + (z - bz) * (z - bz);
  if (have && distance > .012f) {
    userActivity();
    lastMotion = millis();
  }
  if (!have || distance > .012f) {
    bx = x;
    by = y;
    bz = z;
    have = true;
  }
  motion.update(x, y, z, dt, rate);
  target = motion.target;
}
static int overlayRotation = -1;
static int16_t uiTop = 0, uiBottom = 0, uiLeft = 0, uiRight = 0;
void rebuildOverlay() {
  uiClear(overlay.getFramebuffer());
  uiRotation = rotation;
  overlay.setRotation(rotation);
  drawUI(overlay, 0);
  overlayRotation = rotation;
  uiTop = 480; uiBottom = 0; uiLeft = 480; uiRight = 0;
  for (int r = 0; r < 480; r++)
    if (uiLo[r] < uiHi[r]) {
      uiTop = std::min<int>(uiTop, r); uiBottom = r + 1;
      uiLeft = std::min(uiLeft, uiLo[r]); uiRight = std::max(uiRight, uiHi[r]);
    }
}
void loop() {
  io();
  if(adapter.clearIdleRoute(data.as<JsonObject>(),millis())) {flights.clear();dirty=true;}
  if (otaActive || (otaNoticeUntil && (int32_t)(otaNoticeUntil - millis()) > 0)) {
    delay(1);
    return;
  }
  uint32_t now = micros();
  sampleMotion(now);
  static float orientationAngle=0;
  static uint32_t settledAt=0;
  if(fabsf(remainderf(target-orientationAngle,2*liquid::kPi))>.035f) {
    orientationAngle=target; settledAt=millis();
  }
  if(millis()-settledAt>320 && fabsf(remainderf(target-rotation*liquid::kPi/2,2*liquid::kPi))>52*liquid::kPi/180) {
    rotation=((int)lroundf(target/(liquid::kPi/2))%4+4)%4;
    orientation.turnTo(rotation,millis()); dirty=true;
  }
  if (screenOff) {
    orientation.snap(rotation);
    lastStep = now;
    delay(5);
    return;
  }
  bool known = !data["quota"]["remaining"].isNull();
  float wanted = known ? data["quota"]["remaining"].as<float>() / 100 : 0;
  // Physics advances in ~4 ms chunks between frames, not once per frame.
  if (!chargingMode.active && now - lastStep >= 4000) {
    float dt = std::min((now - lastStep) / 1000000.f, .1f);
    lastStep = now;
    fill += (wanted - fill) * (1 - expf(-3 * dt));
    if (!known)
      fill = 0;
    fluid.step(motion, viscosity, fill * kLiquidMaxFill, dt);
  }
  if (!frameClock.ready(now)) {
    delay(1);
    return;
  }
  bool moving = fabsf(fill - wanted) > .0002f || !fluid.settled(target);
  bool turning=orientation.active(millis());
  float contentAngle=orientation.sample(millis());
  const bool routing = !chargingMode.active && !setupMode && screen == 2;
  bool flying = routing && !flights.empty();
  if (!dirty && !turning && !orientation.wasActive && !(screen == 1 && !setupMode && !chargingMode.active && known && moving) &&
      !flying)
    return;
  orientation.wasActive=turning;
  // The UI layer is redrawn only when its content changes, not per liquid frame.
  if (dirty || flying || overlayRotation != rotation)
    rebuildOverlay();
  dirty = false;
  bool liquidVisible = !chargingMode.active && screen == 1 && known && fill > .001f;
  static liquid::Shape shape;
  static int32_t surface[2801];
  int32_t surfaceTop = 0, surfaceBottom = 0;
  if (liquidVisible) {
    shape.update(fluid, fill * kLiquidMaxFill);
    shape.raster(surface, 2801, surfaceTop, surfaceBottom);
  }
  int32_t dx = (int32_t)(shape.c * 65536), dy = (int32_t)(-shape.s * 65536);
  // During a turn the overlay (drawn at the final quarter) is resampled by the
  // remaining angle, limited to the UI bounding box.
  float delta = contentAngle - rotation * liquid::kPi / 2;
  float deltaCos = cosf(delta), deltaSin = sinf(delta);
  int32_t contentCos=lroundf(deltaCos*65536), contentSin=lroundf(deltaSin*65536);
  const uint16_t air = palette[0], deep = palette[kPalette - 1];
  const int32_t airLimit = -(kSurfaceIndex << 14),
                deepLimit = (kPalette - 1 - kSurfaceIndex) << 14;
  transferUs = 0;
  for (int sy = 0; sy < 480; sy += H) {
    int index;
    xQueueReceive(freeBuffers, &index, portMAX_DELAY);
    auto &c = canvases[index];
    uint16_t *pixels = c.getFramebuffer();
    if (liquidVisible) {
      for (int row = 0; row < H; row++) {
        float yy = sy + row - 239.5f;
        int32_t lx =
                    (int32_t)((-239.5f * shape.c + yy * shape.s + 350) * 65536),
                ly = (int32_t)((239.5f * shape.s + yy * shape.c) * 65536);
        uint16_t *dest = pixels + row * 480;
        int32_t lyEnd = ly + 479 * dy, lyMin = std::min(ly, lyEnd),
                lyMax = std::max(ly, lyEnd);
        if (lyMax - surfaceTop < airLimit || lyMin - surfaceBottom >= deepLimit) {
          uint32_t pair = lyMax - surfaceTop < airLimit ? air * 0x10001u : deep * 0x10001u;
          uint32_t *wide = (uint32_t *)dest;
          for (int x = 0; x < 240; x++) wide[x] = pair;
          continue;
        }
        for (int x = 0; x < 480; x++) {
          int v = ((ly - surface[lx >> 14]) >> 14) + kSurfaceIndex;
          *dest++ = palette[std::max(0, std::min(kPalette - 1, v))];
          lx += dx;
          ly += dy;
        }
      }
    } else
      c.fillScreen(chargingMode.active ? 0x0000 : routing ? route_view::theme(config.routeLight).bg : 0x0861);
    // Rotate only the content; liquid remains in the physical gravity frame.
    const uint16_t *ui=overlay.getFramebuffer();
    for(int row=0;row<H;row++) {
      int y=sy+row;
      uint16_t *dest=pixels+row*480;
      if(!turning) {
        const uint16_t *src=ui+y*480; const uint8_t *alpha=uiAlpha+y*480;
        for(int x=uiLo[y];x<uiHi[y];x++) {
          uint16_t color=src[x];
          if(color==0x0001) continue;
          uint8_t a=alpha[x];
          dest[x]=a==255?color:blendFast(color,dest[x],a);
        }
        continue;
      }
      if(uiTop>=uiBottom) continue;
      float ux0=239.5f-239.5f*deltaCos+(y-239.5f)*deltaSin;
      float uy0=239.5f+239.5f*deltaSin+(y-239.5f)*deltaCos;
      float from=0,to=479;
      auto limit=[&](float p,float step,float lo,float hi) {
        if(fabsf(step)<1e-6f) { if(p<lo||p>hi) to=-1; return; }
        float a=(lo-p)/step,b=(hi-p)/step;
        from=std::max(from,std::min(a,b)); to=std::min(to,std::max(a,b));
      };
      limit(ux0,deltaCos,uiLeft-1,uiRight);
      limit(uy0,-deltaSin,uiTop-1,uiBottom);
      int x0=(int)ceilf(from), x1=(int)floorf(to);
      int32_t rx=lroundf(ux0*65536)+x0*contentCos, ry=lroundf(uy0*65536)-x0*contentSin;
      for(int x=x0;x<=x1;x++,rx+=contentCos,ry-=contentSin) {
        int ux=(rx+32768)>>16,uy=(ry+32768)>>16;
        if(ux<0||ux>=480||uy<0||uy>=480)continue;
        int source=uy*480+ux;
        if(ui[source]!=0x0001) dest[x]=blendFast(ui[source],dest[x],uiAlpha[source]);
      }
    }
    if(screen==1&&!setupMode&&!chargingMode.active) for(int i=1;i<10;i++) c.drawFastHLine(458,48*i-sy,i%2?7:12,0x7bef);
    Transfer t{index, sy};
    xQueueSend(transfers, &t, portMAX_DELAY);
  }
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  size_t flightCount = flights.size();
  flights.erase(
      std::remove_if(flights.begin(), flights.end(),
                     [](const Flight &f) { return route_flights::finished(millis(), f.start, route_flights::lifetime(f.kind)); }),
      flights.end());
  if (flightCount != flights.size())
    dirty = true;
  frames++;
  totalFrames++;
}

void userActivity(bool chargingInteraction) {
  // Charging mode wakes and restarts its timeout only on entry or touch.
  if (chargingMode.active && !chargingInteraction)
    return;
  lastActivity = millis();
  if (screenOff) {
    screenOff = false;
    requestedOff = false;
    dirty = true;
    flights.clear();
    fluid.reset(target);
    fill = data["quota"]["remaining"].isNull()
               ? 0
               : data["quota"]["remaining"].as<float>() / 100;
  }
}
void startSetup() {
  userActivity();
  setupMode = true;
  setupStarted = millis();
  dirty = true;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(setupSSID.c_str(), adminCode.c_str());
}
void identityIO(bool online) {
  if (!identityJobs) return;
  static uint32_t lastRead=0, revision=0;
  if (revision!=configRevision) {
    revision=configRevision;
    identityHttp=0;
    identityMatches=backgroundFiltered=0;
    lastRead=0;
  }
  const bool needUsage=config.showIdentity || !config.background;
  IdentityJob *job=nullptr;
  if (xQueueReceive(identityResults,&job,0)==pdTRUE) {
    identityBusy=false;
    if (needUsage && job->connection.revision==configRevision &&
        job->generation==adapter.pid && routeMode=="sse" && channelOK[2]) {
      identityHttp=job->code;
      if (adapter.applyUsage(job->key,job->result,config,data.as<JsonObject>(),flights)) {
        if (!config.background && job->result.background) {
          ++backgroundFiltered;
          data.garbageCollect();
        } else if (job->result.account.length()) ++identityMatches;
        if (screen==2 && !screenOff) dirty=true;
      }
    }
    delete job;
  }
  if (!online || identityBusy || !needUsage || routeMode!="sse" ||
      !channelOK[2] || screen!=2 || screenOff || setupMode || chargingMode.active ||
      otaActive || wifiPending || wifiScanning || wifiScanPending) return;
  const uint32_t now=millis();
  const uint32_t gap=(identityHttp==401 || identityHttp==403 || identityHttp==429) ? 60000 :
                       config.background ? 1000 : 500;
  if (lastRead && now-lastRead<gap) return;
  auto *entry=adapter.identities.next(now);
  if (!entry) return;
  job=new IdentityJob;
  job->connection={config.url,config.apiKey,2,configRevision,0,config.background,config.showIdentity};
  job->generation=adapter.pid;
  job->key=entry->key;
  if (xQueueSend(identityJobs,&job,0)!=pdTRUE) { delete job; return; }
  identityBusy=true;
  lastRead=entry->checked=now;
  ++entry->reads;
}

void updateUsbPower(bool usb) {
  if (usb == usbPower)
    return;
  usbPower = usb;
  if (!usb)
    chargingMode.exit();
  for (auto &t : due)
    t = 0;
  userActivity();
  dirty = true;
}
void powerIO() {
  uint32_t now = millis();
  if (pmuOK && now - lastPowerRead >= 1000) {
    lastPowerRead = now;
    bool usb = pmu.isVbusIn(), battery = pmu.isBatteryConnect(),
         charge = pmu.isCharging();
    int pct = battery ? pmu.getBatteryPercent() : -1,
        mv = battery ? pmu.getBattVoltage() : 0;
    bool done =
        battery && pmu.getChargerStatus() == XPOWERS_AXP2101_CHG_DONE_STATE;
    updateUsbPower(usb);
    if (battery != batteryPresent || charge != charging ||
        pct != batteryPercent || done != chargeDone)
      dirty = true;
    batteryPresent = battery;
    charging = charge;
    chargeDone = done;
    batteryPercent = pct;
    batteryMv = mv;
    // Debounced low-voltage shutdown; percentage alone is not a calibrated
    // gauge.
    if (!usbPower && batteryPresent && mv > 0 && mv < 3300) {
      if (!lowSince)
        lowSince = now;
      if (now - lowSince >= 30000 && !otaActive)
        pmu.shutdown();
    } else
      lowSince = 0;
  }
  bool low = batteryPresent && batteryPercent >= 0 && batteryPercent <= 10;
  auto decision =
      power::evaluate(config.power, usbPower, low, now - lastActivity,
                      chargingMode.active);
  pollInterval = decision.pollMs;
  if (otaActive || (otaNoticeUntil && (int32_t)(otaNoticeUntil - now) > 0)) {
    requestedOff = screenOff = dimmed = false;
    return;
  }
  if (decision.off != screenOff) {
    screenOff = decision.off;
    requestedOff = screenOff;
    dirty = true;
    flights.clear();
  }
  dimmed = decision.dim;
  requestedBrightness = decision.brightness;
  if (previewBrightness >= 0 && !chargingMode.active) {
    if ((int32_t)(previewUntil - now) > 0 &&
        ((previewSource == "usb") == usbPower))
      requestedBrightness = previewBrightness;
    else if ((int32_t)(previewUntil - now) <= 0)
      previewBrightness = -1;
  }
  if (noticeUntil && (int32_t)(now - noticeUntil) >= 0) {
    noticeUntil = 0;
    dirty = true;
  }
}
void networkIO() {
  PollResult *r = nullptr;
  if (xQueueReceive(pollResults, &r, 0) == pdTRUE) {
    networkBusy = false;
    if (r->revision == configRevision) {
      int i = r->channel;
      bool wasOK = channelOK[i];
      bool ok = r->code == 200 && !r->error.length();
      if(i==2 && r->mode.length())routeMode=r->mode;
      channelOK[i] = ok;
      channelError[i] = r->error;
      if (ok) channelTime[i] = millis();
      const bool heartbeat = i==2 && r->mode=="sse" && r->body["snapshot"]==false &&
                             !r->body["events"].size() && adapter.baseline[2];
      if (ok && !heartbeat) {
        bool changed = false;
        auto root = data.as<JsonObject>();
        if (root.isNull())
          root = data.to<JsonObject>();
        const char *section = i==0 ? "quota" : i==1 ? "usage" : "route";
        String before = jsonText(root[section]);
        if (i == 0) {
          float old = number(data["quota"]["remaining"]);
          bool base = adapter.baseline[0];
          changed = adapter.quotas(r->body.as<JsonObjectConst>(), config, root);
          lastState = millis();
          float next = number(data["quota"]["remaining"]);
          if (!base || screenOff)
            fill = isfinite(next) ? next / 100 : 0;
          if (changed && !screenOff && isfinite(next)) {
            if (isfinite(old))
              fluid.splash(liquid::clamp((next - old) * 8, -160, 320));
            quotaNotice = adapter.notice.length()       ? adapter.notice
                          : isfinite(old) && next > old ? "QUOTA RESTORED"
                          : next < old                  ? "QUOTA UPDATED"
                                                        : "";
            if (quotaNotice.length())
              noticeUntil = millis() + 5000;
          }
        } else if (i == 1)
          changed = adapter.usage(r->body.as<JsonObjectConst>(), root);
        else {
          if(r->mode=="sse" && r->body["snapshot"]==true)flights.clear();
          changed = r->mode=="sse" ? adapter.routeFeed(r->body.as<JsonObjectConst>(), root, config.showIdentity, config.background) : adapter.trace(r->body.as<JsonObjectConst>(), config, root);
        }
        if (changed && power::dataWakes(config.power, usbPower))
          userActivity();
        else if (changed && !screenOff && !chargingMode.active)
          lastActivity = millis();
        if (i == 2 && !screenOff) {
          for (JsonObject e : data["route"]["events"].as<JsonArray>()) {
            if (flights.size() >= route_flights::capacity)
              break;
            String eventKey = e["key"] | "";
            // Event keys are pid:requestId:suffix; include both identity parts.
            int separator = eventKey.indexOf(':', eventKey.indexOf(':') + 1);
            String request = eventKey.substring(0, separator);
            String kind=e["kind"] | "", target=e["target"] | "";
            if(kind=="attempt" || kind=="response") {
              bool visible=false;
              for(JsonObject t:data["route"]["targets"].as<JsonArray>())
                if(target==(t["key"]|"")) { visible=true; break; }
              if(!visible) continue;
            }
            uint32_t start = route_flights::nextStart(flights, request, kind, target, millis());
            flights.push_back({eventKey, kind, target,
                               request, e["failed"] | false, start});
          }
        }
        if (i == 2)
          data["route"].remove("events");
        if (before != jsonText(root[section]))
          dirty = true;
        data.garbageCollect();
      } else if (!ok)
        adapter.baseline[i] = false;
      if (wasOK != ok)
        dirty = true;
    }
    delete r;
  }
  static bool connected = false;
  bool online = WiFi.status() == WL_CONNECTED;
  if (online != connected) {
    connected = online;
    dirty = true;
    if (online) {
      MDNS.end();
      MDNS.begin("magpie-screen");
      MDNS.addService("http", "tcp", 80);
    }
    ++configRevision;
    adapter.reset();
    for (auto &t : due)
      t = 0;
    if (!online)
      for (int i = 0; i < 3; i++) {
        channelOK[i] = false;
        channelError[i] = "Wi-Fi disconnected";
      }
  }
  identityIO(online);
  if (networkBusy || otaActive || wifiPending || wifiScanPending || wifiScanning || !online ||
      config.url.isEmpty() || config.apiKey.isEmpty())
    return;
  uint32_t now = millis();
  for (int n = 0; n < 3; n++) {
    int i = (pollCursor + n) % 3;
    // Keep an already-open SSE stream responsive while looking at the route
    // page on battery. Other channels retain their normal power policy.
    const bool live = i==2 && routeMode=="sse" && channelOK[2] && screen==2 &&
                      !screenOff && !chargingMode.active && !setupMode;
    if (due[i] && (int32_t)(now - due[i]) < 0 && !(live && now-channelTime[i]>=1000))
      continue;
    auto *job = new PollJob{config.url, config.apiKey, i, configRevision,
                            i == 2 && adapter.baseline[2] ? adapter.seq : 0, config.background, config.showIdentity};
    uint32_t interval = usbPower ? (i == 2   ? 1000
                                    : i == 1 ? 15000
                                             : 10000)
                                 : pollInterval;
    due[i] = now + (live ? 1000u : interval);
    networkBusy = true;
    pollCursor = (i + 1) % 3;
    xQueueSend(pollJobs, &job, 0);
    break;
  }
}
bool saveStandalone(JsonDocument &d, String &error) {
  if (!d["config"].is<JsonObject>()) {
    error = "Config object required";
    return false;
  }
  DeviceConfig next = config;
  if (!parseConfig(d["config"], next, error))
    return false;
  int n = screen;
  float v = viscosity;
  if (!d["screen"].isNull()) {
    if (!d["screen"].is<int>() || (n = d["screen"].as<int>()) < 1 || n > 3) {
      error = "Invalid screen";
      return false;
    }
  }
  if (!d["viscosity"].isNull()) {
    if (!d["viscosity"].is<float>() ||
        !isfinite(v = d["viscosity"].as<float>()) || v < 0 || v > 1) {
      error = "Invalid viscosity";
      return false;
    }
  }
  DynamicJsonDocument saved(4096);
  configJSON(saved.to<JsonObject>(), next, true);
  String raw;
  serializeJson(saved, raw);
  if (prefs.putString("standalone", raw) != raw.length()) {
    error = "Could not save configuration";
    return false;
  }
  bool source = next.url != config.url || next.apiKey != config.apiKey;
  bool select = next.provider != config.provider ||
                next.accountId != config.accountId ||
                next.windowId != config.windowId;
  bool routing = next.background != config.background || next.showIdentity != config.showIdentity;
  bool wifiChanged = next.wifiCompatibility != config.wifiCompatibility;
  config = next;
  if (wifiChanged) {
    wifiWeakSecurity = false;
    wifiPending = ssid.length() > 0;
    WiFi.setMinSecurity(minimumWifiAuth());
  }
  motion.setAccelBias(config.accelBiasXG, config.accelBiasYG);
  motion.setLevelOffsets(config.levelOffset(0), config.levelOffset(1),
                         config.levelOffset(2), config.levelOffset(3));
  target = motion.target;
  viscosity = v;
  if (prefs.getFloat("viscosity", .45f) != v)
    prefs.putFloat("viscosity", v);
  selectScreen(n);
  updatePalette();
  makePalette();
  if (source || select || routing) {
    configRevision++;
    adapter.reset();
    flights.clear();
    for (auto &t : due)
      t = 0;
    if (source) {
      data.clear();
      adapter.accounts.clear();
      lastState = 0;
      for (int i = 0; i < 3; i++) {
        channelOK[i] = false;
        channelTime[i] = 0;
        channelError[i] = "";
      }
    } else if (select) {
      data.remove("quota");
      channelOK[0] = false;
      lastState = 0;
    }
    if (routing)
      data.remove("route");
  }
  previewBrightness = -1;
  dirty = true;
  return true;
}
void setupStandaloneWeb() {
  // Read the latest normal sampling result; diagnostics do not reconfigure
  // the IMU, adjust calibration, or introduce extra sensor reads.
  web.on("/api/motion", HTTP_GET, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    StaticJsonDocument<1536> d;
    d["imu"] = imuOK;
    d["valid"] = motionSampleSequence != 0;
    d["sequence"] = motionSampleSequence;
    d["ageMs"] = motionSampleSequence ? millis() - motionSampleAt : 0;
    if (motionSampleSequence) {
      d["xG"] = sampleX;
      d["yG"] = sampleY;
      d["zG"] = sampleZ;
      d["planarG"] = sqrtf(sampleX * sampleX + sampleY * sampleY);
      float raw = atan2f(sampleX, sampleY);
      d["rawDegrees"] = raw * 180 / liquid::kPi;
      float x = sampleX - motion.biasX, y = sampleY - motion.biasY;
      float calibrated = atan2f(x, y);
      d["biasXG"] = motion.biasX;
      d["biasYG"] = motion.biasY;
      d["calibratedXG"] = x;
      d["calibratedYG"] = y;
      d["calibratedPlanarG"] = sqrtf(x * x + y * y);
      d["calibratedDegrees"] = calibrated * 180 / liquid::kPi;
      d["correctionDegrees"] = motion.calibration.correction(calibrated) * 180 / liquid::kPi;
      d["targetDegrees"] = remainderf(target, 2 * liquid::kPi) * 180 / liquid::kPi;
      d["liquidDegrees"] = remainderf(fluid.angle, 2 * liquid::kPi) * 180 / liquid::kPi;
    }
    d["gyroDegreesPerSecond"] = nullptr;
    if (std::isfinite(sampleGyroZ)) d["gyroDegreesPerSecond"] = sampleGyroZ * 180 / liquid::kPi;
    d["holding"] = motion.holding;
    d["screenOff"] = screenOff;
    String body;
    serializeJson(d, body);
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", body);
  });
  auto page = []() {
    web.sendHeader("Cache-Control", "no-store");
    web.send_P(200, "text/html; charset=utf-8", CONFIG_PAGE);
  };
  web.on("/", HTTP_GET, []() {
    web.sendHeader("Location", "/config");
    web.send(302);
  });
  web.on("/config", HTTP_GET, page);
  web.on("/api/status", HTTP_GET, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    StaticJsonDocument<3072> d;
    status(d.to<JsonObject>());
    String body;
    serializeJson(d, body);
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", body);
  });
  web.on("/api/config", HTTP_GET, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    DynamicJsonDocument d(40000);
    configJSON(d.createNestedObject("config"), config);
    auto accounts=d.createNestedArray("accounts");
    for(JsonObject a:adapter.accounts.as<JsonArray>())accounts.add(a);
    d["ssid"] = ssid;
    status(d.createNestedObject("status"));
    String body;
    serializeJson(d, body);
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", body);
  });
  web.on("/api/config", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    DynamicJsonDocument d(4096);
    String error;
    bool ok = !deserializeJson(d, web.arg("plain")) && saveStandalone(d, error);
    StaticJsonDocument<256> reply;
    reply["ok"] = ok;
    reply["error"] = error;
    String body;
    serializeJson(reply, body);
    web.send(ok ? 200 : 400, "application/json", body);
  });
  web.on("/api/wifi/scan", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    if (otaActive) {
      web.send(409, "application/json", "{\"error\":\"更新固件期间无法扫描 Wi-Fi\"}");
      return;
    }
    if (!wifiScanning && !wifiScanPending) {
      wifiScanDiagnostic = false;
      wifiScanPending = true;
    }
    web.send(202, "application/json", "{\"state\":\"scanning\"}");
  });
  web.on("/api/wifi/scan", HTTP_GET, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", wifiScanning || wifiScanPending
        ? "{\"state\":\"scanning\",\"networks\":[]}" : wifiNetworksJSON);
  });
  web.on("/api/wifi", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    StaticJsonDocument<512> d;
    String error;
    bool ok = !deserializeJson(d, web.arg("plain"));
    d["op"] = "wifi";
    ok = ok && command(d, false, error);
    StaticJsonDocument<256> reply;
    reply["ok"] = ok;
    reply["error"] = error;
    String body;
    serializeJson(reply, body);
    web.send(ok ? 200 : 400, "application/json", body);
  });
  web.on("/api/preview", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    StaticJsonDocument<256> d;
    bool ok = !deserializeJson(d, web.arg("plain"));
    String source = d["source"] | "";
    int b = d["brightness"] | 0;
    ok = ok && d["brightness"].is<int>() && b >= 10 && b <= 255 &&
         (source == "usb" || source == "battery");
    if (ok) {
      userActivity();
      previewSource = source;
      previewBrightness = b;
      previewUntil = millis() + 5000;
    }
    web.send(ok ? 200 : 400, "application/json",
             ok ? "{\"ok\":true}" : "{\"error\":\"Invalid brightness\"}");
  });
  web.on("/api/wake", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    userActivity();
    web.send(200, "application/json", "{\"ok\":true}");
  });
  web.on("/api/refresh", HTTP_POST, []() {
    if (!authorized()) {
      web.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
      return;
    }
    for (auto &t : due)
      t = 0;
    web.send(200, "application/json", "{\"ok\":true}");
  });
}
