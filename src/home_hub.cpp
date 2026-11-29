#include <Arduino.h>
#include <TFT_eSPI.h>
#include <TFT_Touch.h>
#include <WiFi.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <IRremoteESP8266.h>
#include <IRsend.h>
#include <esp_wifi.h>
#include <time.h>
#include "board_config.h"
#include "bridge_client.h"
#include "theme.h"
#include "hotspot.h"
#include "radio_probe.h"
#include <esp_system.h>

namespace {

enum class Page : uint8_t { Home, Devices, Wifi, Keyboard, Bluetooth, Infrared, Settings, Bridge, Forget, Hotspot, SavedBle, Radio };
enum class Input : uint8_t { Ssid, Password, BridgeUrl, BridgeKey, IrCode, HotspotDns };

struct Rect {
  int x, y, w, h;
  bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Credentials {
  char ssid[33];
  char password[65];
};

struct Network {
  String ssid;
  int32_t rssi;
  bool open;
};

constexpr Rect kBack{10, 198, 60, 32};
constexpr Rect kPrev{75, 198, 43, 32};
constexpr Rect kNext{123, 198, 43, 32};
constexpr Rect kPrimary{172, 198, 138, 32};
constexpr Rect kWifiManual{172, 198, 68, 32};
constexpr Rect kWifiScan{245, 198, 65, 32};
constexpr Rect kHomeCards[] = {{10, 45, 146, 64}, {164, 45, 146, 64}, {10, 117, 146, 64}, {164, 117, 146, 64}};
constexpr Rect kHomeSettings{10, 190, 300, 40};
constexpr Rect kBridgeRows[] = {{10, 43, 300, 44}, {10, 93, 300, 44}, {10, 143, 300, 44}};
constexpr Rect kKeyboardActions[] = {{8, 194, 45, 38}, {57, 194, 45, 38}, {106, 194, 50, 38}, {160, 194, 43, 38}, {207, 194, 50, 38}, {261, 194, 51, 38}};
constexpr uint32_t kSleepChoices[] = {Board::kDefaultSleepMs, 30000, 60000, 0};
constexpr uint8_t kRows = 4;
constexpr uint8_t kMaxNetworks = 24;
constexpr uint8_t kMaxBle = 16;
constexpr uint32_t kJoinTimeout = 18000;
constexpr uint32_t kReconnectInterval = 20000;
constexpr const char* kKeyRows[][3] = {
  {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
  {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"},
  {"1234567890", "-_.:/@#?&", "!$%*+=,"},
  {"[]{}()<>\\|", "~\x60^;\"'", ""},
};
constexpr uint8_t kKeyModes = sizeof(kKeyRows) / sizeof(kKeyRows[0]);
constexpr const char* kModeNames[] = {"abc", "ABC", "123", "sym"};

TFT_eSPI tft;
TFT_Touch touch(Board::kTouchCs, Board::kTouchClock, Board::kTouchDin, Board::kTouchDout);
Preferences preferences;
IRsend irsend(Board::kIrPin);
NimBLEScan* bleScanner = nullptr;

Page page = Page::Home;
Page keyboardParent = Page::Home;
Input input = Input::Ssid;
Credentials savedWifi{};
Credentials candidate{};
Network networks[kMaxNetworks];
Bridge::Device devices[Bridge::kMaxDevices];
String bleNames[kMaxBle];
int bleRssi[kMaxBle];
String bleAddresses[kMaxBle];
struct SavedBeacon { char address[22]; char name[48]; };
SavedBeacon savedBle[kMaxBle]{};
uint8_t savedCount = 0, savedOffset = 0;
String hotspotPassword;
IPAddress hotspotDns(1,1,1,1);
String hotspotMessage;
String radioMessage = "Select your installed module.";
bool requestedHotspot = false;
String selectedSsid;
String failedSsid;
String failedPassword;
String bridgeUrl;
String bridgeKey;
String irCode = "20DF10EF";
String keyboardValue;
String keyboardTitle;
String message;
String deviceMessage = "Tap Refresh to look for devices.";
String wifiMessage = "Scan for a 2.4 GHz network.";
String bleMessage = "Tap Scan to discover nearby Bluetooth LE devices.";
String irMessage = "NEC infrared transmitter on GPIO 27.";
String settingsMessage;
String bridgeMessage = "Enter the bridge address and access key.";
uint8_t themeIndex = 0;
uint8_t sleepIndex = 0;
int8_t utcOffset = 0;
uint8_t wifiCount = 0, wifiOffset = 0, deviceCount = 0, deviceOffset = 0, bleCount = 0, bleOffset = 0;
uint8_t keyboardMode = 0;
bool preferencesReady = false, keyboardRevealed = false;
bool wifiScanning = false, wifiJoining = false, wifiOnline = false, bleScanning = false;
bool staleDevices = true, displaySleeping = false, redraw = true;
bool touchDown = false, touchConsumed = false, touchMoved = false;
int tapX = 0, tapY = 0;
uint32_t touchSince = 0, lastSample = 0, lastInteraction = 0, joinStarted = 0, lastReconnect = 0;
uint32_t lastClockCheck = 0;
String lastClock;

const Theme& colors() { return kThemes[themeIndex]; }
bool isSecret() { return input == Input::Password || input == Input::BridgeKey; }
Rect row(uint8_t i) { return {10, 42 + i * 38, 300, 34}; }
Rect settingsRow(uint8_t i) { return {10, 42 + i * 30, 300, 27}; }

String fitted(String text, int limit, uint8_t size = 1) {
  tft.setTextSize(size);
  if (tft.textWidth(text, 1) <= limit) return text;
  while (text.length() && tft.textWidth(text + "...", 1) > limit) {
    size_t end = text.length() - 1;
    while (end && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80) --end;
    text.remove(end);
  }
  return text + "...";
}

void textAt(const String& text, int x, int y, int limit, uint16_t foreground, uint16_t background, uint8_t size = 1) {
  tft.setTextColor(foreground, background);
  tft.drawString(fitted(text, limit, size), x, y, 1);
}

void rightText(const String& text, int x, int y, int limit, uint16_t foreground, uint16_t background) {
  tft.setTextColor(foreground, background);
  tft.drawRightString(fitted(text, limit), x, y, 1);
}

void header(const String& title, const String& status) {
  const Theme& c = colors();
  tft.fillScreen(c.background);
  tft.fillRect(0, 0, Board::kWidth, 36, c.header);
  tft.drawFastHLine(0, 35, Board::kWidth, c.surfaceRaised);
  textAt(title, 10, 10, 196, c.text, c.header, 2);
  rightText(status, 310, 14, 104, c.accent, c.header);
}

void button(Rect area, const String& label, bool primary = false) {
  const Theme& c = colors();
  const uint16_t fill = primary ? c.accent : c.surfaceRaised;
  tft.fillRoundRect(area.x, area.y, area.w, area.h, 6, fill);
  tft.setTextColor(primary ? c.background : c.text, fill);
  tft.drawCentreString(fitted(label, area.w - 8), area.x + area.w / 2, area.y + (area.h - 8) / 2, 1);
}

void card(Rect area, const String& label, const String& detail, bool accent = false) {
  const Theme& c = colors();
  tft.fillRoundRect(area.x, area.y, area.w, area.h, 6, c.surface);
  const int offset = area.h >= 42 ? 9 : 6;
  textAt(label, area.x + 8, area.y + offset, area.w - 16, c.text, c.surface, area.h >= 42 ? 2 : 1);
  textAt(detail, area.x + 8, area.y + area.h - 12, area.w - 16, accent ? c.success : c.muted, c.surface);
}

void line(Rect area, const String& label, const String& detail, bool accent = false) {
  const Theme& c = colors();
  tft.fillRoundRect(area.x, area.y, area.w, area.h, 6, c.surface);
  const int y = area.y + (area.h - 8) / 2;
  const int detailWidth = detail.length() ? min(area.w / 2, static_cast<int>(detail.length() * 6 + 3)) : 0;
  textAt(label, area.x + 8, y, area.w - detailWidth - 20, c.text, c.surface);
  rightText(detail, area.x + area.w - 8, y, detailWidth, accent ? c.success : c.muted, c.surface);
}

void footer(const String& primary, uint8_t offset = 0, uint8_t count = 0) {
  button(kBack, "Back");
  if (offset) button(kPrev, "Prev");
  if (offset + kRows < count) button(kNext, "Next");
  if (primary.length()) button(kPrimary, primary, true);
}

void bottom(const String& value, int y = 232) {
  const Theme& c = colors();
  textAt(value, 10, y, 300, c.muted, c.background);
}

void open(Page target) {
  page = target;
  redraw = true;
}

void readSettings() {
  preferencesReady = preferences.begin("cydhub2", false);
  if (!preferencesReady) return;
  const size_t savedSize = preferences.getBytesLength("saved_ble");
  if (savedSize && savedSize <= sizeof(savedBle) && savedSize % sizeof(SavedBeacon) == 0 &&
      preferences.getBytes("saved_ble", savedBle, savedSize) == savedSize) {
    savedCount = savedSize / sizeof(SavedBeacon);
    for (uint8_t i = 0; i < savedCount; ++i) {
      savedBle[i].address[21] = 0;
      savedBle[i].name[47] = 0;
    }
  }
  hotspotPassword = preferences.getString("ap_pass", "");
  hotspotDns = IPAddress(preferences.getUInt("ap_dns", uint32_t(hotspotDns)));
  themeIndex = preferences.getUChar("theme", 0) % kThemeCount;
  sleepIndex = preferences.getUChar("sleep", 0) % 4;
  utcOffset = preferences.isKey("utc_offset") ? preferences.getChar("utc_offset") : preferences.getChar("utc", 0);
  if (utcOffset < -12 || utcOffset > 14) utcOffset = 0;
  const char* urlKey = preferences.isKey("bridge_url") ? "bridge_url" : "bridgeUrl";
  const char* keyKey = preferences.isKey("bridge_key") ? "bridge_key" : "bridgeKey";
  const char* irKey = preferences.isKey("ir_code") ? "ir_code" : "irCode";
  bridgeUrl = preferences.getString(urlKey, "");
  while (bridgeUrl.endsWith("/")) bridgeUrl.remove(bridgeUrl.length() - 1);
  bridgeKey = preferences.getString(keyKey, "");
  irCode = preferences.getString(irKey, "20DF10EF");
}

String saveString(const char* key, const String& value, const char* success) {
  if (!preferencesReady) return "Applied until restart; storage unavailable";
  if (!value.length()) {
    if (preferences.isKey(key) && !preferences.remove(key)) return "Applied until restart; could not clear setting";
  } else if (preferences.putString(key, value) != value.length()) {
    return "Applied until restart; could not save setting";
  }
  return success;
}

void startClock() {
  char zone[12];
  snprintf(zone, sizeof(zone), "UTC%+d", -utcOffset);
  if (WiFi.status() == WL_CONNECTED) configTzTime(zone, "pool.ntp.org", "time.nist.gov");
  else {
    setenv("TZ", zone, 1);
    tzset();
  }
}

void pollClock(uint32_t now) {
  if (now - lastClockCheck < 1000) return;
  lastClockCheck = now;
  const time_t stamp = time(nullptr);
  if (stamp < 1700000000) return;
  struct tm local{};
  char value[6];
  if (!localtime_r(&stamp, &local) || !strftime(value, sizeof(value), "%H:%M", &local)) return;
  if (lastClock != value) {
    lastClock = value;
    if (page == Page::Home) redraw = true;
  }
}

void beginWifi(const Credentials& credentials) {
  WiFi.setMinSecurity(credentials.password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
  WiFi.begin(credentials.ssid, credentials.password);
  lastReconnect = millis();
}

void startWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  const bool hasRecord = preferencesReady && preferences.getBytesLength("wifi_v3") == sizeof(savedWifi);
  if (hasRecord) {
    preferences.getBytes("wifi_v3", &savedWifi, sizeof(savedWifi));
  } else {
    wifi_config_t old{};
    if (esp_wifi_get_config(WIFI_IF_STA, &old) == ESP_OK) {
      memcpy(savedWifi.ssid, old.sta.ssid, sizeof(old.sta.ssid));
      memcpy(savedWifi.password, old.sta.password, sizeof(old.sta.password));
    }
  }
  savedWifi.ssid[32] = '\0';
  savedWifi.password[64] = '\0';
  if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK) {
    wifiMessage = "Could not initialize Wi-Fi settings.";
    return;
  }
  if (savedWifi.ssid[0]) beginWifi(savedWifi);
}

void scanWifi() {
  if (wifiJoining || wifiScanning || bleScanning) return;
  WiFi.scanDelete();
  wifiScanning = WiFi.scanNetworks(true, true) == WIFI_SCAN_RUNNING;
  wifiMessage = wifiScanning ? "Scanning 2.4 GHz networks..." : "Could not start Wi-Fi scan";
  redraw = true;
}

void rememberNetwork(int index) {
  Network candidateNetwork{WiFi.SSID(index), WiFi.RSSI(index), WiFi.encryptionType(index) == WIFI_AUTH_OPEN};
  if (!candidateNetwork.ssid.length()) return;
  for (uint8_t i = 0; i < wifiCount; ++i) {
    if (networks[i].ssid != candidateNetwork.ssid) continue;
    if (networks[i].rssi >= candidateNetwork.rssi) return;
    for (uint8_t j = i + 1; j < wifiCount; ++j) networks[j - 1] = networks[j];
    --wifiCount;
    break;
  }
  uint8_t position = 0;
  while (position < wifiCount && networks[position].rssi >= candidateNetwork.rssi) ++position;
  if (position == kMaxNetworks) return;
  if (wifiCount < kMaxNetworks) ++wifiCount;
  for (uint8_t i = wifiCount - 1; i > position; --i) networks[i] = networks[i - 1];
  networks[position] = candidateNetwork;
}

void joinWifi(const String& password) {
  candidate = {};
  memcpy(candidate.ssid, selectedSsid.c_str(), selectedSsid.length());
  memcpy(candidate.password, password.c_str(), password.length());
  wifiJoining = true;
  joinStarted = millis();
  wifiMessage = "Joining " + selectedSsid + "...";
  beginWifi(candidate);
  open(Page::Wifi);
}

void forgetWifi() {
  savedWifi = {};
  candidate = {};
  failedSsid = "";
  failedPassword = "";
  wifiJoining = false;
  const bool saved = preferencesReady && preferences.putBytes("wifi_v3", &savedWifi, sizeof(savedWifi)) == sizeof(savedWifi);
  const bool flashSelected = esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK;
  const bool disconnected = WiFi.disconnect(false, flashSelected);
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  settingsMessage = saved && disconnected ? "Saved Wi-Fi cleared." : "Wi-Fi disconnected; check saved settings after restart.";
  open(Page::Settings);
}

void pollWifi(uint32_t now) {
  if (wifiScanning) {
    const int count = WiFi.scanComplete();
    if (count != WIFI_SCAN_RUNNING) {
      wifiScanning = false;
      wifiCount = wifiOffset = 0;
      for (int i = 0; i < count; ++i) rememberNetwork(i);
      WiFi.scanDelete();
      wifiMessage = count < 0 ? "Wi-Fi scan failed; tap Scan to retry." :
        wifiCount ? String(wifiCount) + " networks found" : "No networks found; scan again or enter an SSID.";
      if (page == Page::Wifi) redraw = true;
    }
  }

  const wl_status_t status = WiFi.status();
  const bool connected = status == WL_CONNECTED;
  if (connected != wifiOnline) {
    wifiOnline = connected;
    if (connected) startClock();
    else staleDevices = true;
    if (page != Page::Keyboard) redraw = true;
  }

  if (wifiJoining && connected && WiFi.SSID() == candidate.ssid) {
    savedWifi = candidate;
    candidate = {};
    wifiJoining = false;
    failedSsid = "";
    failedPassword = "";
    const bool saved = preferencesReady && preferences.putBytes("wifi_v3", &savedWifi, sizeof(savedWifi)) == sizeof(savedWifi);
    wifiMessage = saved ? "Connected: " + WiFi.localIP().toString() : "Connected; Wi-Fi settings could not be saved.";
    if (page == Page::Wifi) redraw = true;
  } else if (wifiJoining && now - joinStarted >= kJoinTimeout) {
    wifiJoining = false;
    failedSsid = candidate.ssid;
    failedPassword = candidate.password;
    candidate = {};
    WiFi.disconnect(false, false);
    wifiMessage = status == WL_NO_SSID_AVAIL ? "Network not found. Check the SSID and signal." :
      "Could not join. Check the password and security.";
    if (savedWifi.ssid[0]) beginWifi(savedWifi);
    if (page == Page::Wifi) redraw = true;
  } else if (!wifiJoining && !wifiScanning && !connected && savedWifi.ssid[0] &&
             now - lastReconnect >= kReconnectInterval) {
    beginWifi(savedWifi);
  }
}

String wifiStatus() {
  if (wifiJoining) return "Joining...";
  if (wifiOnline) return WiFi.SSID();
  return savedWifi.ssid[0] ? "Reconnecting" : "Offline";
}

void requestBridge(Bridge::Action action, const String& id = "") {
  String& feedback = action == Bridge::Action::Test ? bridgeMessage : deviceMessage;
  if (Bridge::busy()) return;
  if (!wifiOnline || !Bridge::validBase(bridgeUrl)) {
    feedback = wifiOnline ? "Set the address in Settings > Web Bridge." : "Connect to Wi-Fi first.";
  } else if (!Bridge::start(action, bridgeUrl, bridgeKey, id)) {
    feedback = "Could not start request; try again.";
  } else {
    feedback = action == Bridge::Action::Toggle ? "Sending command..." : "Contacting bridge...";
  }
  redraw = true;
}

void pollBridge() {
  Bridge::Job* job = Bridge::takeResult();
  if (!job) return;
  const bool current = bridgeUrl == job->base && bridgeKey == job->key;
  if (current && job->action == Bridge::Action::Test) {
    bridgeMessage = job->message;
  } else if (current) {
    deviceMessage = job->message;
    if (job->action == Bridge::Action::List) {
      staleDevices = !job->ok || !wifiOnline;
      if (job->ok) {
        deviceCount = job->count;
        for (uint8_t i = 0; i < deviceCount; ++i) devices[i] = std::move(job->devices[i]);
        if (deviceOffset >= deviceCount) deviceOffset = deviceCount ? ((deviceCount - 1) / kRows) * kRows : 0;
      }
    } else if (job->ok) {
      for (uint8_t i = 0; i < deviceCount; ++i) {
        if (devices[i].id == job->id) {
          devices[i].state = job->devices[0].state;
          devices[i].online = job->devices[0].online;
          break;
        }
      }
    } else {
      staleDevices = true;
      deviceMessage += ". Tap Refresh.";
    }
  }
  delete job;
  if (page == Page::Devices || page == Page::Bridge) redraw = true;
}

void scanBluetooth() {
  if (bleScanning || wifiScanning || wifiJoining) return;
  if (!bleScanner) {
    if (!NimBLEDevice::init("CYD Home")) {
      bleMessage = "Could not initialize Bluetooth.";
      redraw = true;
      return;
    }
    bleScanner = NimBLEDevice::getScan();
    bleScanner->setActiveScan(true);
    bleScanner->setMaxResults(kMaxBle);
  }
  bleScanner->clearResults();
  bleScanning = bleScanner->start(5000, false, true);
  bleMessage = bleScanning ? "Scanning for five seconds..." : "Could not start Bluetooth scan.";
  redraw = true;
}

void pollBluetooth() {
  if (!bleScanning || bleScanner->isScanning()) return;
  bleScanning = false;
  auto results = bleScanner->getResults();
  bleCount = min(results.getCount(), static_cast<int>(kMaxBle));
  bleOffset = 0;
  for (uint8_t i = 0; i < bleCount; ++i) {
    const auto* device = results.getDevice(i);
    String name = device->getName().c_str();
    bleAddresses[i] = String(device->getAddress().toString().c_str()) + "/" + String(device->getAddress().getType());
    bleNames[i] = name.length() ? name : String(device->getAddress().toString().c_str());
    bleRssi[i] = device->getRSSI();
  }
  bleScanner->clearResults();
  bleMessage = bleCount ? String(bleCount) + " nearby devices" : "No nearby Bluetooth LE devices found.";
  if (page == Page::Bluetooth || page == Page::SavedBle) redraw = true;
}

bool validIrCode(const String& code) {
  if (code.length() != 8) return false;
  for (size_t i = 0; i < code.length(); ++i) if (!isHexadecimalDigit(code[i])) return false;
  return true;
}

void sendIr() {
  if (validIrCode(irCode)) {
    irsend.sendNEC(strtoul(irCode.c_str(), nullptr, 16), 32);
    irMessage = "NEC command transmitted.";
  } else {
    irMessage = "Enter an eight-digit NEC code first.";
  }
  redraw = true;
}

void edit(Input target, const String& title, const String& initial, Page parent) {
  input = target;
  keyboardParent = parent;
  keyboardTitle = title;
  keyboardValue = initial;
  keyboardMode = 0;
  keyboardRevealed = false;
  message = "";
  open(Page::Keyboard);
}

void editPassword() {
  edit(Input::Password, "Wi-Fi password", selectedSsid == failedSsid ? failedPassword : "", Page::Wifi);
}

void drawInput() {
  const Theme& c = colors();
  tft.fillRect(0, 38, Board::kWidth, 41, c.background);
  tft.fillRoundRect(8, 41, 304, 31, 5, c.surfaceRaised);
  String shown = keyboardValue;
  if (isSecret() && !keyboardRevealed) {
    for (size_t i = 0; i < shown.length(); ++i) shown.setCharAt(i, '*');
  }
  if (shown.length() > 47) shown = "..." + shown.substring(shown.length() - 44);
  textAt(shown.length() ? shown : "<empty>", 15, 53, 290, c.text, c.surfaceRaised);
  tft.fillRect(0, 232, Board::kWidth, 8, c.background);
  bottom(message);
}

Rect keyArea(uint8_t rowIndex, int key, int count) {
  const int start = 8 + key * 304 / count;
  const int end = 8 + (key + 1) * 304 / count;
  return {start, 79 + rowIndex * 37, end - start, 37};
}

void drawKeyboard() {
  header(keyboardTitle, kModeNames[keyboardMode]);
  drawInput();
  for (uint8_t i = 0; i < 3; ++i) {
    const char* keys = kKeyRows[keyboardMode][i];
    const int count = strlen(keys);
    for (int key = 0; key < count; ++key) {
      Rect area = keyArea(i, key, count);
      area.w -= 2;
      area.h -= 3;
      button(area, String(keys[key]));
    }
  }
  const char* labels[] = {kModeNames[(keyboardMode + 1) % kKeyModes],
    isSecret() ? (keyboardRevealed ? "Hide" : "Show") : "Clear",
    "Space", "Del", "Cancel", input == Input::Password ? "Join" : input == Input::Ssid ? "Next" : "Save"};
  for (uint8_t i = 0; i < 6; ++i) button(kKeyboardActions[i], labels[i], i == 5);
}

bool validPassword(const String& password) {
  const size_t length = password.length();
  if (!length || (length >= 8 && length <= 63)) return true;
  if (length != 64) return false;
  for (size_t i = 0; i < length; ++i) if (!isHexadecimalDigit(password[i])) return false;
  return true;
}

void invalidateDevices() {
  deviceCount = deviceOffset = 0;
  staleDevices = true;
  deviceMessage = "Tap Refresh to look for devices.";
}

void finishEdit() {
  switch (input) {
    case Input::Ssid:
      if (!keyboardValue.length()) { message = "Enter a network name."; break; }
      selectedSsid = keyboardValue;
      editPassword();
      break;
    case Input::Password:
      if (!validPassword(keyboardValue)) {
        message = "Use 8-63 characters, 64 hex, or empty for open Wi-Fi.";
      } else {
        joinWifi(keyboardValue);
      }
      break;
    case Input::BridgeUrl:
      keyboardValue.trim();
      while (keyboardValue.endsWith("/")) keyboardValue.remove(keyboardValue.length() - 1);
      if (!Bridge::validBase(keyboardValue)) { message = "Use a LAN URL like http://192.168.1.20:8787"; break; }
      bridgeUrl = keyboardValue;
      bridgeMessage = saveString("bridge_url", bridgeUrl, "Address saved. Tap Test to check the connection.");
      invalidateDevices();
      open(Page::Bridge);
      break;
    case Input::BridgeKey:
      keyboardValue.trim();
      if (keyboardValue.indexOf(' ') >= 0) { message = "Access keys cannot contain spaces."; break; }
      bridgeKey = keyboardValue;
      // An explicit empty value overrides the old camel-case setting on upgrade.
      if (preferencesReady && !bridgeKey.length()) preferences.remove("bridgeKey");
      bridgeMessage = saveString("bridge_key", bridgeKey, "Key updated. Tap Test to check the connection.");
      invalidateDevices();
      open(Page::Bridge);
      break;
    case Input::HotspotDns: {
      IPAddress dns;
      if (!dns.fromString(keyboardValue) || !uint32_t(dns) || dns[0] == 0 || dns[0] == 127 || dns[0] >= 224) {
        message = "Enter a unicast IPv4 DNS address.";
        break;
      }
      hotspotDns = dns;
      const bool saved = preferencesReady && preferences.putUInt("ap_dns", uint32_t(dns));
      if (Hotspot::active()) Hotspot::stop();
      hotspotMessage = saved ? "DNS saved. Rejoin hotspot to renew DHCP." : "DNS set for this session.";
      open(Page::Hotspot);
      break;
    }
    case Input::IrCode:
      keyboardValue.trim();
      if (!validIrCode(keyboardValue)) { message = "Use 8 hexadecimal digits, for example 20DF10EF."; break; }
      irCode = keyboardValue;
      irCode.toUpperCase();
      irMessage = saveString("ir_code", irCode, "NEC code saved.");
      open(Page::Infrared);
      break;
  }
  if (page != Page::Keyboard) keyboardValue = "";
}

void typeKey(char character) {
  constexpr size_t limits[] = {32, 64, 160, 128, 8, 15};
  if (keyboardValue.length() < limits[static_cast<uint8_t>(input)]) keyboardValue += character;
  else message = "Maximum length reached.";
}

void handleKeyboard(int x, int y) {
  message = "";
  for (uint8_t i = 0; i < 3; ++i) {
    const char* keys = kKeyRows[keyboardMode][i];
    const int count = strlen(keys);
    for (int key = 0; key < count; ++key) {
      if (!keyArea(i, key, count).contains(x, y)) continue;
      typeKey(keys[key]);
      drawInput();
      return;
    }
  }
  if (kKeyboardActions[0].contains(x, y)) {
    keyboardMode = (keyboardMode + 1) % kKeyModes;
    redraw = true;
  } else if (kKeyboardActions[1].contains(x, y)) {
    if (isSecret()) keyboardRevealed = !keyboardRevealed;
    else keyboardValue = "";
    redraw = true;
  } else if (kKeyboardActions[2].contains(x, y)) {
    typeKey(' ');
    drawInput();
  } else if (kKeyboardActions[3].contains(x, y)) {
    if (keyboardValue.length()) keyboardValue.remove(keyboardValue.length() - 1);
    drawInput();
  } else if (kKeyboardActions[4].contains(x, y)) {
    keyboardValue = "";
    open(keyboardParent);
  } else if (kKeyboardActions[5].contains(x, y)) {
    finishEdit();
    if (page == Page::Keyboard && !redraw) drawInput();
  }
}

String pageLabel(uint8_t offset, uint8_t count) {
  return count ? String(offset / kRows + 1) + "/" + String((count + kRows - 1) / kRows) : "";
}

String deviceLabel(const Bridge::Device& device) {
  if (!device.online) return "Unavailable";
  if (device.state == "on") return "On";
  if (device.state == "off") return "Off";
  if (device.state == "open") return "Open";
  if (device.state == "closed") return "Closed";
  if (device.state == "opening") return "Opening";
  if (device.state == "closing") return "Closing";
  return device.state;
}

void drawHome() {
  header("CYD HOME", lastClock.length() ? lastClock : (wifiOnline ? "ONLINE" : "OFFLINE"));
  card(kHomeCards[0], "Devices", "Smart home controls");
  card(kHomeCards[1], "Wi-Fi", wifiStatus(), wifiOnline);
  card(kHomeCards[2], "Bluetooth", "Nearby BLE devices");
  card(kHomeCards[3], "IR remote", "Send NEC commands");
  line(kHomeSettings, "Settings", "Display, time and bridge");
}

void drawDevices() {
  header("DEVICES", pageLabel(deviceOffset, deviceCount));
  for (uint8_t i = 0; i < kRows && deviceOffset + i < deviceCount; ++i) {
    const auto& device = devices[deviceOffset + i];
    const bool active = device.state == "on" || device.state == "open";
    line(row(i), device.name, staleDevices ? "Stale" : deviceLabel(device), !staleDevices && active);
  }
  if (!deviceCount) card({10, 65, 300, 70}, "Smart home", deviceMessage);
  footer(Bridge::busy() ? "Working..." : "Refresh", deviceOffset, deviceCount);
  bottom(deviceMessage);
}

Rect wifiRow(uint8_t i) { return {10, 42 + i * 31, 300, 28}; }

void drawWifi() {
  header("WI-FI", wifiStatus());
  for (uint8_t i = 0; i < kRows && wifiOffset + i < wifiCount; ++i) {
    const Network& network = networks[wifiOffset + i];
    line(wifiRow(i), network.ssid, String(network.open ? "Open " : "") + String(network.rssi) + " dBm",
         wifiOnline && WiFi.SSID() == network.ssid);
  }
  if (!wifiCount) {
    card({10, 43, 300, 58}, wifiOnline ? WiFi.SSID() : "Wi-Fi setup",
         wifiOnline ? "IP " + WiFi.localIP().toString() : wifiMessage, wifiOnline);
    card({10, 109, 300, 53}, "Enter network name", "Use this for a hidden SSID.");
  }
  footer("", wifiOffset, wifiCount);
  button({186,167,124,27}, "Hotspot");
  button(kWifiManual, "Enter SSID");
  button(kWifiScan, wifiScanning ? "Scanning" : wifiJoining ? "Joining" : "Scan", true);
  bottom(wifiMessage);
}

bool updateSaved(int remove, int add) {
  SavedBeacon next[kMaxBle]{};
  uint8_t count = 0;
  for (uint8_t i = 0; i < savedCount; ++i) if (i != remove) next[count++] = savedBle[i];
  if (add >= 0) {
    if (count >= kMaxBle) { bleMessage = "Saved list is full."; return false; }
    bleAddresses[add].toCharArray(next[count].address, sizeof(next[count].address));
    bleNames[add].toCharArray(next[count].name, sizeof(next[count].name));
    ++count;
  }
  const size_t size = count * sizeof(SavedBeacon);
  if (!preferencesReady || (size ? preferences.putBytes("saved_ble", next, size) != size :
      !preferences.remove("saved_ble"))) { bleMessage = "Could not save BLE list."; return false; }
  memcpy(savedBle, next, sizeof(next));
  savedCount = count;
  if (savedOffset >= count) savedOffset = count ? ((count - 1) / kRows) * kRows : 0;
  return true;
}

int savedIndex(const String& address) {
  for (uint8_t i = 0; i < savedCount; ++i) if (address == savedBle[i].address) return i;
  return -1;
}

void drawBluetooth() {
  header("BLUETOOTH", pageLabel(bleOffset, bleCount));
  for (uint8_t i = 0; i < kRows && bleOffset + i < bleCount; ++i) {
    uint8_t index = bleOffset + i;
    line(row(i), bleNames[index], String(savedIndex(bleAddresses[index]) >= 0 ? "* " : "") + String(bleRssi[index]) + " dBm");
  }
  if (!bleCount) card({10, 65, 300, 70}, "BLE discovery", "Nearby names, addresses and signal strength");
  footer("", bleOffset, bleCount);
  button(kWifiManual, "Saved");
  button(kWifiScan, bleScanning ? "Scanning" : "Scan", true);
  bottom(bleMessage);
}

void drawSavedBle() {
  header("SAVED BLE", pageLabel(savedOffset, savedCount));
  for (uint8_t i = 0; i < kRows && savedOffset + i < savedCount; ++i) {
    const auto& item = savedBle[savedOffset + i];
    String status = "Not seen";
    for (uint8_t j = 0; j < bleCount; ++j) if (bleAddresses[j] == item.address) status = String(bleRssi[j]) + " dBm";
    line(row(i), item.name, status);
  }
  if (!savedCount) card({10,65,300,70}, "No saved devices", "Tap a Bluetooth scan result to save it.");
  footer(bleScanning ? "Scanning..." : "Scan", savedOffset, savedCount);
  bottom(bleMessage);
}

void drawHotspot() {
  header("HOTSPOT", Hotspot::active() ? "Sharing IPv4" : wifiOnline ? "Ready" : "No uplink");
  card(kBridgeRows[0], "Network", Hotspot::networkName());
  card(kBridgeRows[1], "Password", hotspotPassword);
  card(kBridgeRows[2], "DNS server", hotspotDns.toString() + " - tap to edit");
  footer(requestedHotspot ? "Stop" : "Start");
  bottom(hotspotMessage);
}

void drawRadio() {
  header("LED RADIO", "SPI CHECK");
  card(kBridgeRows[0], "Check NRF24L01", "2.4 GHz module");
  card(kBridgeRows[1], "Check CC1101", "Sub-GHz module");
  footer("");
  bottom(radioMessage);
}

void drawIr() {
  header("IR REMOTE", "NEC");
  card({10, 51, 300, 60}, "Send command", "0x" + irCode, true);
  card({10, 120, 300, 60}, "Edit NEC code", "Eight hexadecimal digits");
  footer("LED radio");
  bottom(irMessage);
}

void drawSettings() {
  header("SETTINGS", "");
  const uint32_t timeout = kSleepChoices[sleepIndex];
  line(settingsRow(0), "Theme", themeIndex == 0 ? "Ocean" : "Midnight");
  line(settingsRow(1), "Screen sleep", timeout ? String(timeout / 1000) + " seconds" : "Never");
  line(settingsRow(2), "Time zone", String("UTC") + (utcOffset >= 0 ? "+" : "") + String(utcOffset));
  line(settingsRow(3), "Web Bridge", Bridge::validBase(bridgeUrl) ? "Configured" : "Setup");
  line(settingsRow(4), "Forget Wi-Fi", savedWifi.ssid[0] ? savedWifi.ssid : "No saved network");
  footer("");
  bottom(settingsMessage);
}

void drawBridge() {
  header("WEB BRIDGE", wifiOnline ? "LAN" : "OFFLINE");
  card(kBridgeRows[0], "Bridge address", bridgeUrl.length() ? bridgeUrl : "http://LAN-IP:8787");
  card(kBridgeRows[1], "Access key", bridgeKey.length() ? "Configured" : "Set the same key as config.json");
  card(kBridgeRows[2], "Test connection", Bridge::busy() ? "Waiting for device sources..." : "Check the bridge and device sources");
  footer("");
  bottom(bridgeMessage);
}

void drawPage() {
  switch (page) {
    case Page::Home: drawHome(); break;
    case Page::Devices: drawDevices(); break;
    case Page::Wifi: drawWifi(); break;
    case Page::Keyboard: drawKeyboard(); break;
    case Page::Bluetooth: drawBluetooth(); break;
    case Page::SavedBle: drawSavedBle(); break;
    case Page::Hotspot: drawHotspot(); break;
    case Page::Radio: drawRadio(); break;
    case Page::Infrared: drawIr(); break;
    case Page::Settings: drawSettings(); break;
    case Page::Bridge: drawBridge(); break;
    case Page::Forget:
      header("FORGET WI-FI", "");
      card({10, 62, 300, 70}, "Clear saved network?", "You will need its password to join again.");
      footer("Forget");
      break;
  }
}

void paginate(uint8_t& offset, uint8_t count, int x, int y) {
  if (offset && kPrev.contains(x, y)) { offset -= kRows; redraw = true; }
  if (offset + kRows < count && kNext.contains(x, y)) { offset += kRows; redraw = true; }
}

void handleTap(int x, int y) {
  const bool back = kBack.contains(x, y);
  const bool primary = kPrimary.contains(x, y);
  switch (page) {
    case Page::Home:
      if (kHomeCards[0].contains(x, y)) { open(Page::Devices); requestBridge(Bridge::Action::List); }
      else if (kHomeCards[1].contains(x, y)) open(Page::Wifi);
      else if (kHomeCards[2].contains(x, y)) open(Page::Bluetooth);
      else if (kHomeCards[3].contains(x, y)) open(Page::Infrared);
      else if (kHomeSettings.contains(x, y)) open(Page::Settings);
      break;
    case Page::Devices:
      if (back) { open(Page::Home); break; }
      paginate(deviceOffset, deviceCount, x, y);
      if (primary) requestBridge(Bridge::Action::List);
      for (uint8_t i = 0; i < kRows && deviceOffset + i < deviceCount; ++i) {
        if (!row(i).contains(x, y)) continue;
        const auto& device = devices[deviceOffset + i];
        if (staleDevices) { deviceMessage = "Refresh to check current states."; redraw = true; }
        else if (!device.online || device.state == "opening" || device.state == "closing") {
          deviceMessage = "Device unavailable or moving."; redraw = true;
        } else requestBridge(Bridge::Action::Toggle, device.id);
        break;
      }
      break;
    case Page::Wifi:
      if (back) { open(Page::Home); break; }
      if (Rect{186,167,124,27}.contains(x,y)) { open(Page::Hotspot); break; }
      paginate(wifiOffset, wifiCount, x, y);
      if (kWifiScan.contains(x, y)) scanWifi();
      if (wifiScanning || wifiJoining) break;
      if (kWifiManual.contains(x, y) || (!wifiCount && Rect{10, 109, 300, 53}.contains(x, y))) {
        edit(Input::Ssid, "Network name", "", Page::Wifi);
        break;
      }
      for (uint8_t i = 0; i < kRows && wifiOffset + i < wifiCount; ++i) {
        if (!wifiRow(i).contains(x, y)) continue;
        const Network& network = networks[wifiOffset + i];
        selectedSsid = network.ssid;
        if (network.open) joinWifi("");
        else editPassword();
        break;
      }
      break;
    case Page::Keyboard: handleKeyboard(x, y); break;
    case Page::Bluetooth:
      if (back) open(Page::Home);
      else if (kWifiScan.contains(x,y)) scanBluetooth();
      else if (kWifiManual.contains(x,y)) open(Page::SavedBle);
      else {
        paginate(bleOffset, bleCount, x, y);
        for (uint8_t i = 0; i < kRows && bleOffset + i < bleCount; ++i) {
          if (!row(i).contains(x,y)) continue;
          const int index = bleOffset + i;
          const int saved = savedIndex(bleAddresses[index]);
          if (updateSaved(saved, saved < 0 ? index : -1)) bleMessage = saved < 0 ? "Saved device." : "Removed from Saved.";
          redraw = true;
          break;
        }
      }
      break;
    case Page::SavedBle:
      if (back) open(Page::Bluetooth);
      else if (primary) scanBluetooth();
      else paginate(savedOffset, savedCount, x, y);
      break;
    case Page::Hotspot:
      if (back) open(Page::Wifi);
      else if (primary) {
        requestedHotspot = !requestedHotspot;
        if (!requestedHotspot && Hotspot::active()) Hotspot::stop();
        hotspotMessage = requestedHotspot ? "Waiting for upstream Wi-Fi." : "Hotspot stopped.";
        redraw = true;
      } else if (kBridgeRows[2].contains(x,y)) edit(Input::HotspotDns, "DNS address", hotspotDns.toString(), Page::Hotspot);
      break;
    case Page::Radio:
      if (back) open(Page::Infrared);
      else if (kBridgeRows[0].contains(x,y) || kBridgeRows[1].contains(x,y)) {
        radioMessage = checkLedRadio(kBridgeRows[1].contains(x,y));
        redraw = true;
      }
      break;
    case Page::Infrared:
      if (back) open(Page::Home);
      else if (primary) open(Page::Radio);
      else if (Rect{10, 51, 300, 60}.contains(x, y)) sendIr();
      else if (Rect{10, 120, 300, 60}.contains(x, y)) edit(Input::IrCode, "NEC code", irCode, Page::Infrared);
      break;
    case Page::Settings:
      if (back) { open(Page::Home); break; }
      if (settingsRow(0).contains(x, y)) {
        themeIndex = (themeIndex + 1) % kThemeCount;
        settingsMessage = preferencesReady && preferences.putUChar("theme", themeIndex) ? "" : "Theme could not be saved.";
      } else if (settingsRow(1).contains(x, y)) {
        sleepIndex = (sleepIndex + 1) % 4;
        settingsMessage = preferencesReady && preferences.putUChar("sleep", sleepIndex) ? "" : "Sleep setting could not be saved.";
      } else if (settingsRow(2).contains(x, y)) {
        utcOffset = utcOffset >= 14 ? -12 : utcOffset + 1;
        settingsMessage = preferencesReady && preferences.putChar("utc_offset", utcOffset) ? "" : "Time zone could not be saved.";
        startClock();
      } else if (settingsRow(3).contains(x, y)) open(Page::Bridge);
      else if (settingsRow(4).contains(x, y)) open(Page::Forget);
      redraw = true;
      break;
    case Page::Bridge:
      if (back) open(Page::Settings);
      else if (kBridgeRows[0].contains(x, y)) edit(Input::BridgeUrl, "Bridge address", bridgeUrl.length() ? bridgeUrl : "http://", Page::Bridge);
      else if (kBridgeRows[1].contains(x, y)) edit(Input::BridgeKey, "Bridge key", bridgeKey, Page::Bridge);
      else if (kBridgeRows[2].contains(x, y)) requestBridge(Bridge::Action::Test);
      break;
    case Page::Forget:
      if (back) open(Page::Settings);
      else if (primary) forgetWifi();
      break;
  }
}

void pollTouch(uint32_t now) {
  if (touch.Pressed()) {
    const int x = touch.X();
    const int y = touch.Y();
    if (x >= Board::kWidth || y >= Board::kHeight) return;
    lastInteraction = lastSample = now;
    if (!touchDown) {
      touchDown = true;
      touchSince = now;
      tapX = x;
      tapY = y;
      touchMoved = false;
      touchConsumed = displaySleeping;
      if (displaySleeping) {
        displaySleeping = false;
        redraw = true;
        digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
      }
    } else if (abs(x - tapX) > 20 || abs(y - tapY) > 20) {
      touchMoved = true;
    }
    return;
  }
  if (touchDown && now - lastSample >= 22) {
    touchDown = false;
    if (!touchConsumed && !touchMoved && lastSample - touchSince >= 8) handleTap(tapX, tapY);
  }
}

} // namespace

void setup() {
  Serial.begin(115200);
  Serial.println("CYD Home Hub 2.2.0");
  tft.init();
  tft.setRotation(1);
  tft.setSwapBytes(true);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, TFT_BACKLIGHT_ON);
  touch.setCal(526, 3443, 750, 3377, Board::kWidth, Board::kHeight, 1);
  readSettings();
  if (hotspotPassword.length() < 8 || hotspotPassword.length() > 63) {
    char generated[17];
    snprintf(generated, sizeof(generated), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    hotspotPassword = generated;
    if (preferencesReady) preferences.putString("ap_pass", hotspotPassword);
  }
  startClock();
  irsend.begin();
  startWifi();
  lastInteraction = millis();
}

void loop() {
  const uint32_t now = millis();
  pollTouch(now);
  pollWifi(now);
  if (Hotspot::active() && (!wifiOnline || wifiJoining)) {
    Hotspot::stop();
    hotspotMessage = "Upstream lost. Waiting for Wi-Fi.";
    if (page == Page::Hotspot) redraw = true;
  }
  static uint32_t nextHotspotAttempt = 0;
  if (requestedHotspot && !Hotspot::active() && wifiOnline && !wifiJoining && !wifiScanning &&
      int32_t(now - nextHotspotAttempt) >= 0) {
    nextHotspotAttempt = now + 5000;
    hotspotMessage = Hotspot::start(hotspotDns, hotspotPassword) ? "Using " + WiFi.SSID() : "Could not start. Retrying...";
    if (page == Page::Hotspot) redraw = true;
  }
  pollBluetooth();
  pollBridge();
  pollClock(now);
  const uint32_t timeout = kSleepChoices[sleepIndex];
  if (!displaySleeping && !touchDown && timeout && now - lastInteraction >= timeout) {
    digitalWrite(TFT_BL, !TFT_BACKLIGHT_ON);
    displaySleeping = true;
  }
  if (!displaySleeping && redraw) {
    redraw = false;
    drawPage();
  }
  delay(5);
}
