#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <NimBLEDevice.h>
#include <LovyanGFX.hpp>
#include <vector>

// ============================================================================
// 1. HOSYOND 4.0" ESP32-32E (ST7796S 320x480 + XPT2046) HARDWARE DRIVER
// ============================================================================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796  _panel_instance;
  lgfx::Bus_SPI       _bus_instance;
  lgfx::Light_PWM     _light_instance;
  lgfx::Touch_XPT2046 _touch_instance;

public:
  LGFX(void) {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host = HSPI_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read  = 20000000;
      cfg.spi_3wire  = false;
      cfg.use_lock   = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 14;
      cfg.pin_mosi = 13;
      cfg.pin_miso = 12;
      cfg.pin_dc   = 2;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }
    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs           = 15;
      cfg.pin_rst          = -1;
      cfg.pin_busy         = -1;
      cfg.panel_width      = 320;
      cfg.panel_height     = 480;
      cfg.offset_x         = 0;
      cfg.offset_y         = 0;
      cfg.offset_rotation  = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable         = true;
      cfg.invert           = false;
      cfg.rgb_order        = false;
      cfg.dlen_16bit       = false;
      cfg.bus_shared       = true;
      _panel_instance.config(cfg);
    }
    {
      auto cfg = _light_instance.config();
      cfg.pin_bl = 27; // Hosyond 4.0" Backlight Pin
      cfg.invert = false;
      cfg.freq   = 44100;
      cfg.pwm_channel = 7;
      _light_instance.config(cfg);
      _panel_instance.setLight(&_light_instance);
    }
    {
      auto cfg = _touch_instance.config();
      cfg.x_min      = 300;
      cfg.x_max      = 3900;
      cfg.y_min      = 200;
      cfg.y_max      = 3900;
      cfg.pin_int    = 36;
      cfg.bus_shared = true;
      cfg.offset_rotation = 0;
      cfg.spi_host   = HSPI_HOST;
      cfg.freq       = 2500000;
      cfg.pin_sclk   = 14;
      cfg.pin_mosi   = 13;
      cfg.pin_miso   = 12;
      cfg.pin_cs     = 33;
      _touch_instance.config(cfg);
      _panel_instance.setTouch(&_touch_instance);
    }
    setPanel(&_panel_instance);
  }
};

LGFX tft;

// ============================================================================
// 2. TACTICAL ARMY RADAR PALETTE (GREEN / BLACK / RED)
// ============================================================================
#define COL_BG         0x0020  // Deep tactical matte black-green
#define COL_PANEL      0x0861  // Dark bunker gray-green
#define COL_GRID       0x0320  // Muted radar grid green
#define COL_GREEN      0x07E8  // Phosphor Radar Green (#00FF41)
#define COL_GREEN_DIM  0x03A0  // Dim phosphor trace
#define COL_RED        0xF844  // Tactical Alert Crimson (#FF1E27)
#define COL_AMBER      0xFD20  // Warning Amber
#define COL_WHITE      0xE73C  // HUD Off-White

// ============================================================================
// 3. DETECTION DATA STRUCTURES & SIGNATURES
// ============================================================================
enum ThreatType {
  THREAT_DRONE = 0,
  THREAT_SKIMMER = 1,
  THREAT_TRACKER = 2
};

struct TargetDevice {
  String mac;
  String name;
  String tag;
  ThreatType type;
  int rssi;
  uint8_t channel;
  float angle;
  uint32_t lastSeen;
};

std::vector<TargetDevice> targets;
portMUX_TYPE targetMux = portMUX_INITIALIZER_UNLOCKED;

int activeTab = 0; // 0: RADAR, 1: DRONES, 2: SKIMMERS, 3: ALERTS
float sweepAngle = 0.0f;
uint8_t currentWifiCh = 1;
unsigned long lastChHop = 0;
unsigned long lastUiDraw = 0;
bool redAlertActive = false;
String lastAlertText = "NO ACTIVE THREATS";

// Known Drone OUIs (DJI, Parrot, Autel, Skydio, Yuneec)
const char* DRONE_OUIS[] = {
  "60:60:1F", "34:D2:62", "48:1C:B9", "04:A8:5A", // DJI
  "90:03:B7", "A0:14:3D", "00:12:1C",             // Parrot
  "EC:5B:CD", "18:D7:93",                         // Autel
  "38:1D:14",                                     // Skydio
  "E0:B6:F5"                                      // Yuneec
};

// Known Skimmer / Serial Bridge BLE Names
const char* SKIMMER_NAMES[] = {
  "HC-05", "HC-06", "HC-08", "JDY-", "MLT-BT05", "BT04-A", "CC41-A", "AT-09", "RN42"
};

// Known Skimmer / Serial Module MAC OUIs
const char* SKIMMER_OUIS[] = {
  "00:14:03", "20:16:07", "98:D3:31", "98:D3:32", "98:D3:41", "98:D3:51", "00:06:66"
};

void recordTarget(String mac, String name, String tag, ThreatType type, int rssi, uint8_t ch) {
  mac.toUpperCase();
  portENTER_CRITICAL(&targetMux);
  bool found = false;
  for (auto &t : targets) {
    if (t.mac == mac) {
      t.rssi = rssi;
      t.channel = ch;
      t.lastSeen = millis();
      if (name.length() > 0 && t.name == "UNKNOWN") t.name = name;
      found = true;
      break;
    }
  }
  if (!found) {
    if (targets.size() >= 60) targets.erase(targets.begin());
    TargetDevice td;
    td.mac = mac;
    td.name = name.length() > 0 ? name : "UNKNOWN";
    td.tag = tag;
    td.type = type;
    td.rssi = rssi;
    td.channel = ch;
    td.angle = (float)(esp_random() % 360) * DEG_TO_RAD;
    td.lastSeen = millis();
    targets.push_back(td);
  }
  if (type == THREAT_DRONE || type == THREAT_SKIMMER) {
    redAlertActive = true;
    lastAlertText = tag + " [" + mac + "] " + String(rssi) + "dBm";
  }
  portEXIT_CRITICAL(&targetMux);
}

// ============================================================================
// 4. WIFI PROMISCUOUS DRONE / REMOTE-ID SNIFFER
// ============================================================================
void IRAM_ATTR wifiPromiscuousCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* pkt = (wifi_promiscuous_pkt_t*)buf;
  const uint8_t* payload = pkt->payload;
  int len = pkt->rx_ctrl.sig_len;
  if (len < 36) return;

  uint8_t frameSubType = payload[0] & 0xF0;
  if (frameSubType != 0x80 && frameSubType != 0x50 && frameSubType != 0xD0) return;

  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           payload[10], payload[11], payload[12], payload[13], payload[14], payload[15]);
  String mac = String(macStr);
  String oui = mac.substring(0, 8);

  for (const char* dOui : DRONE_OUIS) {
    if (oui.equalsIgnoreCase(dOui)) {
      recordTarget(mac, "UAV_RF_LINK", "DRONE OUI", THREAT_DRONE, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
      return;
    }
  }

  int pos = 36;
  String ssid = "";
  bool isRemoteId = false;

  while (pos + 2 < len - 4) {
    uint8_t tagId = payload[pos];
    uint8_t tagLen = payload[pos + 1];
    if (pos + 2 + tagLen > len - 4) break;

    if (tagId == 0 && tagLen > 0 && tagLen <= 32) {
      char ssidBuf[33];
      memcpy(ssidBuf, &payload[pos + 2], tagLen);
      ssidBuf[tagLen] = '\0';
      ssid = String(ssidBuf);
    } else if (tagId == 221 && tagLen >= 4) {
      if ((payload[pos + 2] == 0xFA && payload[pos + 3] == 0x0B && payload[pos + 4] == 0xBC) ||
          (payload[pos + 2] == 0x26 && payload[pos + 3] == 0x37 && payload[pos + 4] == 0x12)) {
        isRemoteId = true;
      }
    }
    pos += 2 + tagLen;
  }

  if (isRemoteId) {
    recordTarget(mac, ssid.length() ? ssid : "REMOTE-ID UAV", "OPEN-DRONE-ID", THREAT_DRONE, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
  } else if (ssid.startsWith("DJI-") || ssid.startsWith("MAVIC") || ssid.startsWith("PHANTOM") ||
             ssid.startsWith("PARROT") || ssid.startsWith("ANAFI") || ssid.startsWith("AUTEL") ||
             ssid.startsWith("SKYDIO") || ssid.startsWith("TELLO")) {
    recordTarget(mac, ssid, "DRONE SSID", THREAT_DRONE, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
  }
}

// ============================================================================
// 5. MAX-SENSITIVITY BLE SKIMMER, DRONE & TRACKER SCANNER
// ============================================================================
class SpectreScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* dev) override {
    String mac = String(dev->getAddress().toString().c_str());
    mac.toUpperCase();
    String name = dev->haveName() ? String(dev->getName().c_str()) : "";
    int rssi = dev->getRSSI();

    if (dev->isAdvertisingService(NimBLEUUID((uint16_t)0xFFFA))) {
      recordTarget(mac, name.length() ? name : "BLE_REMOTE_ID", "BLE DRONE ID", THREAT_DRONE, rssi, 0);
      return;
    }

    for (const char* sName : SKIMMER_NAMES) {
      if (name.indexOf(sName) >= 0) {
        recordTarget(mac, name, "SKIMMER MOD", THREAT_SKIMMER, rssi, 0);
        return;
      }
    }

    String oui = mac.substring(0, 8);
    for (const char* sOui : SKIMMER_OUIS) {
      if (oui.equalsIgnoreCase(sOui)) {
        recordTarget(mac, name.length() ? name : "BT_SERIAL_MOD", "SKIMMER OUI", THREAT_SKIMMER, rssi, 0);
        return;
      }
    }

    if (dev->haveManufacturerData()) {
      std::string mfg = dev->getManufacturerData();
      if (mfg.size() >= 3) {
        uint16_t companyId = (uint8_t)mfg[0] | ((uint8_t)mfg[1] << 8);
        if (companyId == 0x004C && ((uint8_t)mfg[2] == 0x12 || (uint8_t)mfg[2] == 0x07)) {
          recordTarget(mac, "Apple AirTag/FindMy", "AIRTAG", THREAT_TRACKER, rssi, 0);
          return;
        }
        if (companyId == 0x0075 && mfg.size() >= 4 && (uint8_t)mfg[2] == 0x42) {
          recordTarget(mac, "Samsung SmartTag", "SMARTTAG", THREAT_TRACKER, rssi, 0);
          return;
        }
      }
    }

    if (dev->isAdvertisingService(NimBLEUUID((uint16_t)0xFEED))) {
      recordTarget(mac, "Tile Tracker", "TILE", THREAT_TRACKER, rssi, 0);
    } else if (dev->isAdvertisingService(NimBLEUUID((uint16_t)0x3080)) ||
               dev->isAdvertisingService(NimBLEUUID((uint16_t)0x3081)) ||
               name.startsWith("Flipper")) {
      recordTarget(mac, name.length() ? name : "Flipper Zero", "FLIPPER", THREAT_TRACKER, rssi, 0);
    }
  }
};

// ============================================================================
// 6. CUSTOM TACTICAL HOUND + RADAR EMBLEM SPLASH SCREEN
// ============================================================================
void drawTacticalHoundLogo(int cx, int cy) {
  tft.drawCircle(cx, cy, 74, COL_GREEN_DIM);
  tft.drawCircle(cx, cy, 68, COL_GREEN);
  tft.drawLine(cx - 84, cy, cx - 60, cy, COL_RED);
  tft.drawLine(cx + 60, cy, cx + 84, cy, COL_RED);
  tft.drawLine(cx, cy - 84, cx, cy - 60, COL_RED);
  tft.drawLine(cx, cy + 60, cx, cy + 84, COL_RED);

  // Left & Right pointed tactical ears
  tft.fillTriangle(cx - 36, cy - 10, cx - 44, cy - 54, cx - 16, cy - 30, COL_GREEN);
  tft.fillTriangle(cx + 36, cy - 10, cx + 44, cy - 54, cx + 16, cy - 30, COL_GREEN);
  tft.fillTriangle(cx - 33, cy - 16, cx - 39, cy - 44, cx - 21, cy - 28, COL_BG);
  tft.fillTriangle(cx + 33, cy - 16, cx + 39, cy - 44, cx + 21, cy - 28, COL_BG);

  // Armored brow & cheekbones
  tft.fillTriangle(cx - 42, cy - 8, cx, cy - 34, cx + 42, cy - 8, COL_GREEN);
  tft.fillTriangle(cx - 42, cy - 8, cx - 26, cy + 28, cx, cy + 12, COL_GREEN);
  tft.fillTriangle(cx + 42, cy - 8, cx + 26, cy + 28, cx, cy + 12, COL_GREEN);

  // Snout & tactical jaw
  tft.fillTriangle(cx - 24, cy + 10, cx + 24, cy + 10, cx, cy + 52, COL_GREEN);
  tft.fillTriangle(cx - 14, cy + 16, cx + 14, cy + 16, cx, cy + 44, COL_BG);
  tft.fillTriangle(cx - 8, cy + 24, cx + 8, cy + 24, cx, cy + 36, COL_RED);

  // Glowing Crimson Predator Eyes
  tft.fillTriangle(cx - 28, cy - 6, cx - 10, cy + 2, cx - 22, cy + 6, COL_RED);
  tft.fillTriangle(cx + 28, cy - 6, cx + 10, cy + 2, cx + 22, cy + 6, COL_RED);
}

void showBootSplash() {
  tft.fillScreen(COL_BG);
  tft.drawFastHLine(10, 10, 30, COL_GREEN); tft.drawFastVLine(10, 10, 30, COL_GREEN);
  tft.drawFastHLine(440, 10, 30, COL_GREEN); tft.drawFastVLine(470, 10, 30, COL_GREEN);
  tft.drawFastHLine(10, 310, 30, COL_GREEN); tft.drawFastVLine(10, 280, 30, COL_GREEN);
  tft.drawFastHLine(440, 310, 30, COL_GREEN); tft.drawFastVLine(470, 280, 30, COL_GREEN);

  drawTacticalHoundLogo(240, 125);

  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(COL_GREEN, COL_BG);
  tft.drawString("SPECTRE-RF // HOUND OS", 240, 232, 4);
  tft.setTextColor(COL_RED, COL_BG);
  tft.drawString("DRONE REMOTE-ID  |  BLE SKIMMER  |  TRACKER GUARD", 240, 260, 2);

  tft.drawRect(90, 282, 300, 12, COL_GREEN);
  for (int i = 0; i <= 296; i += 8) {
    tft.fillRect(92, 284, i, 8, (i > 220) ? COL_RED : COL_GREEN);
    delay(12);
  }
  delay(350);
}

// ============================================================================
// 7. HUD RENDERING (TOP STATUS, RADAR, TARGET LISTS, BOTTOM TABS)
// ============================================================================
void drawTopBar() {
  tft.fillRect(0, 0, 480, 28, COL_PANEL);
  tft.drawFastHLine(0, 28, 480, redAlertActive ? COL_RED : COL_GREEN);

  tft.fillTriangle(8, 6, 14, 18, 18, 12, COL_GREEN);
  tft.fillTriangle(28, 6, 22, 18, 18, 12, COL_GREEN);
  tft.fillCircle(14, 13, 1, COL_RED);
  tft.fillCircle(22, 13, 1, COL_RED);

  tft.setTextDatum(ML_DATUM);
  tft.setTextColor(COL_GREEN, COL_PANEL);
  tft.drawString("SPECTRE-RF", 36, 14, 2);

  int drones = 0, skimmers = 0, trackers = 0;
  portENTER_CRITICAL(&targetMux);
  for (auto &t : targets) {
    if (t.type == THREAT_DRONE) drones++;
    else if (t.type == THREAT_SKIMMER) skimmers++;
    else trackers++;
  }
  portEXIT_CRITICAL(&targetMux);

  char stats[48];
  snprintf(stats, sizeof(stats), "CH:%02d | UAV:%d SKIM:%d TRK:%d", currentWifiCh, drones, skimmers, trackers);
  tft.setTextDatum(MR_DATUM);
  tft.setTextColor((drones > 0 || skimmers > 0) ? COL_RED : COL_GREEN, COL_PANEL);
  tft.drawString(stats, 472, 14, 2);
}

void drawBottomTabs() {
  const char* labels[4] = {"RADAR", "DRONES", "SKIMMERS", "ALERTS"};
  int tabW = 120;
  int y = 282;
  for (int i = 0; i < 4; i++) {
    int x = i * tabW;
    bool sel = (activeTab == i);
    uint16_t bg = sel ? ((i == 3 && redAlertActive) ? COL_RED : COL_GREEN) : COL_PANEL;
    uint16_t fg = sel ? COL_BG : ((i == 3 && redAlertActive) ? COL_RED : COL_GREEN);

    tft.fillRect(x, y, tabW, 38, bg);
    tft.drawRect(x, y, tabW, 38, COL_GREEN_DIM);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(fg, bg);
    tft.drawString(labels[i], x + tabW / 2, y + 19, 2);
  }
}

void drawRadarView() {
  int cx = 145, cy = 155, r = 110;
  tft.fillRect(0, 29, 290, 252, COL_BG);

  tft.drawCircle(cx, cy, r, COL_GREEN);
  tft.drawCircle(cx, cy, (r * 2) / 3, COL_GRID);
  tft.drawCircle(cx, cy, r / 3, COL_GRID);
  tft.drawFastHLine(cx - r, cy, r * 2, COL_GRID);
  tft.drawFastVLine(cx, cy - r, r * 2, COL_GRID);

  int sx = cx + cos(sweepAngle) * r;
  int sy = cy + sin(sweepAngle) * r;
  tft.drawLine(cx, cy, sx, sy, COL_GREEN);
  int sxTrail = cx + cos(sweepAngle - 0.18f) * r;
  int syTrail = cy + sin(sweepAngle - 0.18f) * r;
  tft.drawLine(cx, cy, sxTrail, syTrail, COL_GREEN_DIM);

  portENTER_CRITICAL(&targetMux);
  for (auto &t : targets) {
    if (millis() - t.lastSeen > 45000) continue;
    int clampedRssi = constrain(t.rssi, -95, -30);
    float distRatio = map(clampedRssi, -30, -95, 12, r - 8) / (float)r;
    int px = cx + cos(t.angle) * (distRatio * r);
    int py = cy + sin(t.angle) * (distRatio * r);

    if (t.type == THREAT_DRONE) {
      tft.fillTriangle(px, py - 6, px - 5, py + 4, px + 5, py + 4, COL_RED);
    } else if (t.type == THREAT_SKIMMER) {
      tft.fillRect(px - 4, py - 4, 8, 8, COL_RED);
    } else {
      tft.fillCircle(px, py, 4, COL_AMBER);
    }
  }
  portEXIT_CRITICAL(&targetMux);

  tft.fillRect(290, 29, 190, 252, COL_BG);
  tft.drawFastVLine(290, 29, 252, COL_GREEN_DIM);

  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(COL_GREEN, COL_BG);
  tft.drawString("SCANNER STATUS", 300, 38, 2);
  tft.drawFastHLine(300, 56, 170, COL_GRID);

  tft.setTextColor(COL_WHITE, COL_BG);
  tft.drawString("BLE DUTY: 100% MAX", 300, 64, 2);
  tft.drawString("WIFI HOP: 2.4G CH1-13", 300, 84, 2);

  tft.fillTriangle(306, 114, 301, 124, 311, 124, COL_RED);
  tft.setTextColor(COL_RED, COL_BG);
  tft.drawString("UAV / REMOTE-ID", 320, 112, 2);

  tft.fillRect(302, 136, 8, 8, COL_RED);
  tft.drawString("BLE SKIMMER MOD", 320, 134, 2);

  tft.fillCircle(306, 162, 4, COL_AMBER);
  tft.setTextColor(COL_AMBER, COL_BG);
  tft.drawString("AIRTAG / TRACKER", 320, 155, 2);

  tft.drawRect(298, 185, 174, 86, redAlertActive ? COL_RED : COL_GREEN_DIM);
  tft.setTextColor(redAlertActive ? COL_RED : COL_GREEN, COL_BG);
  tft.drawString(redAlertActive ? "! THREAT DETECTED !" : "PERIMETER CLEAR", 305, 192, 2);
  tft.setTextColor(COL_WHITE, COL_BG);
  tft.drawString(lastAlertText.substring(0, 21), 305, 216, 2);
  if (lastAlertText.length() > 21) {
    tft.drawString(lastAlertText.substring(21, 42), 305, 236, 2);
  }
}

void drawFilteredListView(int mode) {
  tft.fillRect(0, 29, 480, 252, COL_BG);

  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(COL_GREEN, COL_BG);
  if (mode == 1) tft.drawString("DETECTED DRONES & REMOTE-ID BEACONS", 12, 36, 2);
  else if (mode == 2) tft.drawString("SUSPECTED BLE SKIMMERS & TRACKERS", 12, 36, 2);
  else tft.drawString("ALL TACTICAL RF THREAT LOGS", 12, 36, 2);
  tft.drawFastHLine(12, 55, 456, COL_GREEN_DIM);

  int rowY = 62;
  int shown = 0;

  portENTER_CRITICAL(&targetMux);
  for (int i = (int)targets.size() - 1; i >= 0 && shown < 7; i--) {
    TargetDevice &t = targets[i];
    if (mode == 1 && t.type != THREAT_DRONE) continue;
    if (mode == 2 && t.type == THREAT_DRONE) continue;

    uint16_t rowCol = (t.type == THREAT_TRACKER) ? COL_AMBER : COL_RED;
    tft.drawRect(10, rowY, 460, 28, COL_GRID);
    tft.fillRect(12, rowY + 2, 6, 24, rowCol);

    tft.setTextColor(rowCol, COL_BG);
    tft.drawString("[" + t.tag + "]", 24, rowY + 6, 2);

    tft.setTextColor(COL_WHITE, COL_BG);
    tft.drawString(t.name.substring(0, 16) + " (" + t.mac + ")", 145, rowY + 6, 2);

    tft.setTextDatum(MR_DATUM);
    tft.setTextColor(COL_GREEN, COL_BG);
    tft.drawString(String(t.rssi) + "dBm", 462, rowY + 14, 2);
    tft.setTextDatum(TL_DATUM);

    rowY += 31;
    shown++;
  }
  portEXIT_CRITICAL(&targetMux);

  if (shown == 0) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(COL_GREEN_DIM, COL_BG);
    tft.drawString("SCANNING 2.4GHz SPECTRUM... NO TARGETS IN CATEGORY", 240, 160, 2);
  }
}

// ============================================================================
// 8. SETUP & MAIN LOOP
// ============================================================================
void setup() {
  Serial.begin(115200);

  tft.init();
  tft.setRotation(1); // 480x320 Landscape
  tft.setBrightness(255);

  showBootSplash();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_promiscuous_rx_cb(&wifiPromiscuousCb);
  esp_wifi_set_channel(currentWifiCh, WIFI_SECOND_CHAN_NONE);

  NimBLEDevice::init("");
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEScan* pScan = NimBLEDevice::getScan();
  pScan->setAdvertisedDeviceCallbacks(new SpectreScanCallbacks(), true);
  pScan->setActiveScan(true);
  pScan->setInterval(80);
  pScan->setWindow(80);
  pScan->setDuplicateFilter(false);
  pScan->start(0, nullptr, false);

  tft.fillScreen(COL_BG);
  drawTopBar();
  drawBottomTabs();
}

void loop() {
  if (millis() - lastChHop > 180) {
    lastChHop = millis();
    currentWifiCh = (currentWifiCh % 13) + 1;
    esp_wifi_set_channel(currentWifiCh, WIFI_SECOND_CHAN_NONE);
  }

  uint16_t tx, ty;
  if (tft.getTouch(&tx, &ty)) {
    if (ty >= 275) {
      int tappedTab = constrain(tx / 120, 0, 3);
      if (tappedTab != activeTab) {
        activeTab = tappedTab;
        if (activeTab == 3) redAlertActive = false;
        drawTopBar();
        drawBottomTabs();
        if (activeTab == 0) drawRadarView();
        else drawFilteredListView(activeTab);
        delay(180);
      }
    }
  }

  if (millis() - lastUiDraw > 85) {
    lastUiDraw = millis();
    sweepAngle += 0.14f;
    if (sweepAngle > TWO_PI) sweepAngle -= TWO_PI;

    drawTopBar();
    if (activeTab == 0) {
      drawRadarView();
    } else {
      drawFilteredListView(activeTab);
    }
  }
}
