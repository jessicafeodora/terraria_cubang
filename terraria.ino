/*
 * ╔══════════════════════════════════════════════════════════════╗
 * ║           TERRARIA — Agrotech Monitoring System v2.0         ║
 * ║           Wemos D1 R32 (ESP32) + LittleFS + WebServer        ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  Hardware:                                                   ║
 * ║   • DHT21 (AM2301)        → GPIO17                          ║
 * ║   • Soil Moisture Analog  → GPIO34                          ║
 * ║   • Fan Relay (aktif LOW) → GPIO25                          ║
 * ║   • Pump Relay (aktif LOW)→ GPIO26                          ║
 * ║   • LCD 20×4 I2C          → SDA=GPIO21, SCL=GPIO22          ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  ThingSpeak Fields:                                          ║
 * ║   field1 = Suhu Udara (°C)          → DHT21                 ║
 * ║   field2 = Kelembaban Udara (%)     → DHT21                 ║
 * ║   field3 = Kelembaban Tanah (%)     → analog sensor         ║
 * ║   field4 = Status Kipas (0/1)       → GPIO25                ║
 * ║   field5 = Status Pompa (0/1)       → GPIO26                ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  Libraries (install via Library Manager):                    ║
 * ║   • DHT sensor library   — Adafruit                         ║
 * ║   • Adafruit Unified Sensor                                  ║
 * ║   • ThingSpeak           — MathWorks                         ║
 * ║   • LiquidCrystal I2C   — Frank de Brabander                ║
 * ║   • ArduinoJson          — Benoit Blanchon  ← NEW           ║
 * ║   • WebServer  — built-in ESP32 core (tidak perlu install)   ║
 * ║   • LittleFS   — built-in ESP32 core (tidak perlu install)   ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  Mengapa relay dikontrol via HTTP, bukan ThingSpeak write?   ║
 * ║  ThingSpeak rate limit = 15 detik per channel.               ║
 * ║  Firmware upload sensor tiap 20 detik. Kalau dashboard juga  ║
 * ║  nulis ke channel yang sama saat klik button relay, dan      ║
 * ║  jaraknya < 15 detik dari upload firmware terakhir,          ║
 * ║  ThingSpeak return 0 → JS salah baca sebagai "Write Key      ║
 * ║  error". Fix: relay dikontrol via GET /api/relay langsung    ║
 * ║  ke ESP32 — tidak lewat ThingSpeak sama sekali.              ║
 * ╚══════════════════════════════════════════════════════════════╝
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>        // built-in ESP32 core
#include <ThingSpeak.h>
#include <DHT.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <LittleFS.h>         // built-in ESP32 core
#include <ArduinoJson.h>      // install dari Library Manager

/* ═══════════════════════════════════════════════════════
   ⚙  DEFAULT CONFIG — dioverride oleh /config.json di LittleFS
   ═══════════════════════════════════════════════════════ */
struct Config {
  char          wifi_ssid[64]  = "Feodorajessica";
  char          wifi_pass[64]  = "FRAULEIN";
  unsigned long ts_channel     = 3403064UL;
  char          ts_wr_key[32]  = "MPTKUKR7MQONKJIG";
  char          ts_rd_key[32]  = "NYVNF2XEU94DDSTE";
  float         temp_on        = 30.0f;   // °C — kipas auto ON
  float         soil_on        = 35.0f;   // %  — pompa auto ON
} cfg;

/* ═══════════════════════════════════════════════════════
   📌  PIN
   ═══════════════════════════════════════════════════════ */
#define PIN_SOIL    34   // Soil moisture analog (ADC1_CH6)
#define PIN_DHT     17   // DHT21 data
#define PIN_FAN     25   // Relay kipas (aktif LOW)
#define PIN_PUMP    26   // Relay pompa (aktif LOW)

/* ═══════════════════════════════════════════════════════
   🔢  KALIBRASI SENSOR TANAH
   1. Buka Serial Monitor (115200 baud)
   2. Angkat sensor di udara kering → lihat "ADC raw"
      → masukkan nilainya ke SOIL_DRY
   3. Celup sensor ke air → lihat "ADC raw"
      → masukkan ke SOIL_WET
   ═══════════════════════════════════════════════════════ */
const int SOIL_DRY = 3300;
const int SOIL_WET = 1000;

/* ═══════════════════════════════════════════════════════
   🖥  LCD 20×4
   ═══════════════════════════════════════════════════════ */
#define LCD_ADDR  0x27
#define LCD_COLS  20
#define LCD_ROWS  4

/* ═══════════════════════════════════════════════════════
   ⏱  INTERVAL (ms)
   ═══════════════════════════════════════════════════════ */
const unsigned long T_SENSOR  =  2000UL;  // baca sensor tiap 2 detik
const unsigned long T_LCD     =  4000UL;  // refresh LCD tiap 4 detik
const unsigned long T_UPLOAD  = 20000UL;  // upload ThingSpeak tiap 20 detik

/* ═══════════════════════════════════════════════════════
   📦  OBJEK
   ═══════════════════════════════════════════════════════ */
DHT               dht(PIN_DHT, DHT21);
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);
WiFiClient        wifiClient;
WebServer         server(80);

/* ═══════════════════════════════════════════════════════
   💾  STATE
   ═══════════════════════════════════════════════════════ */
struct SensorData {
  float temp  = 0.0f;
  float humid = 0.0f;
  float soil  = 0.0f;
  bool  valid = false;
} data;

bool fanOn   = false;  // status kipas
bool pumpOn  = false;  // status pompa
bool fanOvr  = false;  // true = kontrol manual via HTTP
bool pumpOvr = false;

unsigned long tLastSensor = 0;
unsigned long tLastLCD    = 0;
unsigned long tLastUpload = 0;
uint8_t lcdPage = 0;

/* ════════════════════════════════════════════════════════
   💾  LITTLEFS — LOAD CONFIG
   Baca /config.json dari flash, override nilai default di atas.
   Kalau file tidak ada, tetap jalan dengan nilai default.
   ════════════════════════════════════════════════════════ */
void loadConfig() {
  // true = format LittleFS jika mount gagal (sekali saja saat pertama)
  if (!LittleFS.begin(true)) {
    Serial.println("[FS] LittleFS gagal mount!");
    return;
  }
  Serial.println("[FS] LittleFS OK");

  if (!LittleFS.exists("/config.json")) {
    Serial.println("[FS] /config.json tidak ada → pakai default hardcoded");
    return;
  }

  File f = LittleFS.open("/config.json", "r");
  if (!f) {
    Serial.println("[FS] Gagal buka /config.json");
    return;
  }

  StaticJsonDocument<512> doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();

  if (err) {
    Serial.printf("[FS] JSON parse error: %s\n", err.c_str());
    return;
  }

  // Overwrite cfg dengan nilai dari file (| = fallback ke default saat key tidak ada)
  strlcpy(cfg.wifi_ssid, doc["wifi_ssid"] | cfg.wifi_ssid, sizeof(cfg.wifi_ssid));
  strlcpy(cfg.wifi_pass, doc["wifi_pass"] | cfg.wifi_pass, sizeof(cfg.wifi_pass));
  strlcpy(cfg.ts_wr_key, doc["ts_wr_key"] | cfg.ts_wr_key, sizeof(cfg.ts_wr_key));
  strlcpy(cfg.ts_rd_key, doc["ts_rd_key"] | cfg.ts_rd_key, sizeof(cfg.ts_rd_key));
  cfg.ts_channel = doc["ts_channel"] | (long)cfg.ts_channel;
  cfg.temp_on    = doc["temp_on"]    | cfg.temp_on;
  cfg.soil_on    = doc["soil_on"]    | cfg.soil_on;

  Serial.printf("[FS] Config loaded — SSID: %s | Channel: %lu\n",
    cfg.wifi_ssid, cfg.ts_channel);
}

/* ═══════════════════════════════════════════════════════
   🔧  RELAY HELPERS
   ═══════════════════════════════════════════════════════ */
void setFan(bool on, const char* src = "AUTO") {
  fanOn = on;
  digitalWrite(PIN_FAN, on ? LOW : HIGH); // aktif LOW
  Serial.printf("[RELAY] Kipas %s [%s]\n", on ? "ON" : "OFF", src);
}

void setPump(bool on, const char* src = "AUTO") {
  pumpOn = on;
  digitalWrite(PIN_PUMP, on ? LOW : HIGH);
  Serial.printf("[RELAY] Pompa %s [%s]\n", on ? "ON" : "OFF", src);
}

/* ═══════════════════════════════════════════════════════
   🌱  BACA SENSOR
   ═══════════════════════════════════════════════════════ */
void readSensors() {
  // Kelembaban tanah — ADC analog
  int raw   = analogRead(PIN_SOIL);
  float pct = (float)(SOIL_DRY - raw) / (float)(SOIL_DRY - SOIL_WET) * 100.0f;
  data.soil = constrain(pct, 0.0f, 100.0f);

  // DHT21 — suhu & kelembaban udara
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  if (!isnan(t) && !isnan(h)) {
    data.temp  = t;
    data.humid = h;
    data.valid = true;
  } else {
    Serial.println("[WARN] DHT21 gagal baca — cek wiring & resistor pull-up 10kΩ");
    data.valid = false;
  }

  Serial.printf("[SENSOR] Suhu:%.1f°C | RH:%.1f%% | Tanah:%.1f%% | ADC raw:%d\n",
    data.temp, data.humid, data.soil, raw);
}

/* ═══════════════════════════════════════════════════════
   🤖  KONTROL OTOMATIS
   Kipas ON  jika suhu udara > cfg.temp_on
   Pompa ON  jika kelembaban tanah < cfg.soil_on
   Jika manual override aktif (fanOvr/pumpOvr), auto dilewati.
   ═══════════════════════════════════════════════════════ */
void autoControl() {
  if (!data.valid) return;

  if (!fanOvr) {
    bool target = (data.temp > cfg.temp_on);
    if (target != fanOn) setFan(target, "AUTO-TEMP");
  }

  if (!pumpOvr) {
    bool target = (data.soil < cfg.soil_on);
    if (target != pumpOn) setPump(target, "AUTO-SOIL");
  }
}

/* ═══════════════════════════════════════════════════════
   ☁  THINGSPEAK UPLOAD
   HANYA field1, field2, field3 (sensor) yang ditulis firmware.
   field4 dan field5 (relay) tidak ditulis firmware —
   supaya tidak bentrok dengan kontrol manual dari web dashboard.
   ═══════════════════════════════════════════════════════ */
void tsUpload() {
  if (WiFi.status() != WL_CONNECTED) return;

  ThingSpeak.setField(1, data.temp);   // field1 = suhu
  ThingSpeak.setField(2, data.humid);  // field2 = kelembaban udara
  ThingSpeak.setField(3, data.soil);   // field3 = kelembaban tanah
  // field4, field5 sengaja tidak diupdate dari sini

  int code = ThingSpeak.writeFields(cfg.ts_channel, cfg.ts_wr_key);
  Serial.printf("[TS] Upload %s (HTTP %d)\n", code == 200 ? "OK" : "GAGAL", code);
}

/* ═══════════════════════════════════════════════════════
   🌐  WEB SERVER — HELPERS
   ═══════════════════════════════════════════════════════ */
String getContentType(const String& path) {
  if (path.endsWith(".html")) return "text/html";
  if (path.endsWith(".css"))  return "text/css";
  if (path.endsWith(".js"))   return "application/javascript";
  if (path.endsWith(".json")) return "application/json";
  if (path.endsWith(".ico"))  return "image/x-icon";
  return "text/plain";
}

void addCORSHeaders() {
  server.sendHeader("Access-Control-Allow-Origin",  "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

/* ═══════════════════════════════════════════════════════
   🌐  API — GET /api/relay?ch=1&val=1
   ch  : 1 = kipas (GPIO25), 2 = pompa (GPIO26)
   val : 1 = ON, 0 = OFF
   Contoh: GET http://<IP>/api/relay?ch=1&val=1
           → {"ok":true,"ch":1,"val":1,"name":"kipas"}
   Catatan: setelah override manual, auto control dinonaktifkan
   untuk channel tersebut. Restart ESP32 untuk reset ke AUTO.
   ═══════════════════════════════════════════════════════ */
void handleRelayAPI() {
  addCORSHeaders();

  if (!server.hasArg("ch") || !server.hasArg("val")) {
    server.send(400, "application/json",
      "{\"error\":\"Parameter ch dan val wajib ada. Contoh: /api/relay?ch=1&val=1\"}");
    return;
  }

  int  ch  = server.arg("ch").toInt();
  int  val = server.arg("val").toInt();
  bool on  = (val == 1);

  String name;
  if (ch == 1) {
    fanOvr = true;
    setFan(on, "HTTP-MANUAL");
    name = "kipas";
  } else if (ch == 2) {
    pumpOvr = true;
    setPump(on, "HTTP-MANUAL");
    name = "pompa";
  } else {
    server.send(400, "application/json",
      "{\"error\":\"ch tidak valid. Gunakan ch=1 (kipas) atau ch=2 (pompa)\"}");
    return;
  }

  String json = String("{\"ok\":true,\"ch\":") + ch
              + ",\"val\":"   + (on ? 1 : 0)
              + ",\"name\":\"" + name + "\"}";
  server.send(200, "application/json", json);
}

/* ═══════════════════════════════════════════════════════
   🌐  API — GET /api/status
   Balasan JSON: semua data sensor + status relay saat ini.
   Web dashboard pakai ini untuk update UI secara lokal
   (realtime, tanpa perlu tunggu ThingSpeak polling 30 detik).
   ═══════════════════════════════════════════════════════ */
void handleStatusAPI() {
  addCORSHeaders();

  // Gunakan StaticJsonDocument supaya tidak fragmentasi heap
  StaticJsonDocument<256> doc;
  doc["temp"]     = roundf(data.temp  * 10) / 10.0f;
  doc["humid"]    = roundf(data.humid * 10) / 10.0f;
  doc["soil"]     = roundf(data.soil  * 10) / 10.0f;
  doc["fan"]      = fanOn   ? 1 : 0;
  doc["pump"]     = pumpOn  ? 1 : 0;
  doc["fan_ovr"]  = fanOvr  ? 1 : 0;
  doc["pump_ovr"] = pumpOvr ? 1 : 0;
  doc["dht_ok"]   = data.valid ? 1 : 0;
  doc["wifi_rssi"]= WiFi.RSSI();

  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

/* ═══════════════════════════════════════════════════════
   🌐  Static Files dari LittleFS
   Semua file di folder data/ (index.html, css/, js/) tersedia
   setelah di-upload dengan tool ESP32 LittleFS Data Upload.
   ═══════════════════════════════════════════════════════ */
void handleStaticFile() {
  addCORSHeaders();

  String path = server.uri();
  if (path == "/" || path == "") path = "/index.html";

  // Cegah path traversal
  if (path.indexOf("..") >= 0) {
    server.send(403, "text/plain", "Forbidden");
    return;
  }

  if (!LittleFS.exists(path)) {
    server.send(404, "text/plain", "404 Not Found: " + path);
    return;
  }

  File f = LittleFS.open(path, "r");
  if (!f) {
    server.send(500, "text/plain", "Failed to open file");
    return;
  }

  server.streamFile(f, getContentType(path));
  f.close();
}

/* ═══════════════════════════════════════════════════════
   🌐  SETUP WEB SERVER
   ═══════════════════════════════════════════════════════ */
void setupWebServer() {
  server.on("/api/relay",  HTTP_GET, handleRelayAPI);
  server.on("/api/status", HTTP_GET, handleStatusAPI);

  // OPTIONS (preflight CORS)
  server.on("/api/relay",  HTTP_OPTIONS, []() {
    addCORSHeaders();
    server.send(204);
  });

  // Semua path lain → serve dari LittleFS
  server.onNotFound(handleStaticFile);

  server.begin();
  Serial.println("[HTTP] Web server aktif di port 80");
}

/* ═══════════════════════════════════════════════════════
   📺  LCD 20×4 — 3 halaman rotasi
   ═══════════════════════════════════════════════════════ */
byte degGlyph[8] = { 0b00110,0b01001,0b01001,0b00110,0,0,0,0 };

void updateLCD() {
  lcd.clear();
  lcdPage = (lcdPage + 1) % 3;

  if (lcdPage == 0) {
    /* ── Halaman 1: Data Sensor ── */
    lcd.setCursor(1, 0); lcd.print("== TERRARIA 2026 ==");

    char b1[21], b2[21], b3[21];
    snprintf(b1, 21, "Tanah : %5.1f %%", data.soil);
    snprintf(b2, 21, "Suhu  : %5.1f", data.temp);
    snprintf(b3, 21, "RH    : %5.1f %%", data.humid);

    lcd.setCursor(0, 1); lcd.print(b1);
    lcd.setCursor(0, 2); lcd.print(b2);
    lcd.write(byte(0));  lcd.print("C");
    lcd.setCursor(0, 3); lcd.print(b3);

  } else if (lcdPage == 1) {
    /* ── Halaman 2: Status Aktuator ── */
    lcd.setCursor(1, 0); lcd.print("== AKTUATOR =======");

    char bFan[21], bPump[21];
    snprintf(bFan,  21, "Kipas: %s %s",
      fanOn  ? "ON " : "OFF", fanOvr  ? "[MAN]  " : "[AUTO] ");
    snprintf(bPump, 21, "Pompa: %s %s",
      pumpOn ? "ON " : "OFF", pumpOvr ? "[MAN]  " : "[AUTO] ");

    lcd.setCursor(0, 1); lcd.print(bFan);
    lcd.setCursor(0, 2); lcd.print(bPump);
    lcd.setCursor(0, 3);
    if (WiFi.status() == WL_CONNECTED) {
      char bip[21];
      snprintf(bip, 21, "%-20s", WiFi.localIP().toString().c_str());
      lcd.print(bip);
    } else {
      lcd.print("WiFi: TERPUTUS      ");
    }

  } else {
    /* ── Halaman 3: Info Koneksi ── */
    lcd.setCursor(1, 0); lcd.print("== KONEKSI ========");
    lcd.setCursor(0, 1);
    if (WiFi.status() == WL_CONNECTED) {
      char bip[21];
      snprintf(bip, 21, "IP: %-16s", WiFi.localIP().toString().c_str());
      lcd.print(bip);
    } else {
      lcd.print("IP: -               ");
    }
    lcd.setCursor(0, 2);
    char bts[21];
    snprintf(bts, 21, "TS CH: %-13lu", cfg.ts_channel);
    lcd.print(bts);
    lcd.setCursor(0, 3);
    lcd.print("WebUI: port 80      ");
  }
}

/* ═══════════════════════════════════════════════════════
   📡  KONEKSI WIFI
   ═══════════════════════════════════════════════════════ */
void connectWiFi() {
  Serial.printf("[WiFi] Connecting to '%s'...\n", cfg.wifi_ssid);

  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Menghubungkan WiFi..");
  lcd.setCursor(0, 1); lcd.print(cfg.wifi_ssid);

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg.wifi_ssid, cfg.wifi_pass);

  uint8_t attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    String ip = WiFi.localIP().toString();
    Serial.printf("\n[WiFi] Connected — IP: %s\n", ip.c_str());
    lcd.setCursor(0, 2); lcd.print("Terhubung!");
    lcd.setCursor(0, 3); lcd.print(ip);
  } else {
    Serial.println("\n[WiFi] GAGAL — mode offline (relay masih bisa auto)");
    lcd.setCursor(0, 2); lcd.print("GAGAL. Mode offline.");
  }
  delay(2000);
}

/* ═══════════════════════════════════════════════════════
   🚀  SETUP
   ═══════════════════════════════════════════════════════ */
void setup() {
  delay(1000);
  Serial.begin(115200);
  Serial.println();
  Serial.println("╔══════════════════════════════════╗");
  Serial.println("║  TERRARIA Agrotech System v2.0   ║");
  Serial.println("║  Wemos D1 R32 + LittleFS + HTTP  ║");
  Serial.println("╚══════════════════════════════════╝");

  /* ── Relay — semua OFF saat boot (aktif LOW → HIGH = OFF) ── */
  pinMode(PIN_FAN,  OUTPUT); digitalWrite(PIN_FAN,  HIGH);
  pinMode(PIN_PUMP, OUTPUT); digitalWrite(PIN_PUMP, HIGH);
  Serial.println("[INIT] GPIO relay OK (semua OFF)");

  /* ── ADC — 12-bit, range 0–3.3V ── */
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  /* ── LCD I2C 2004 ── */
  Wire.begin(); // SDA=GPIO21, SCL=GPIO22
  lcd.init();
  lcd.backlight();
  lcd.createChar(0, degGlyph);
  lcd.setCursor(4, 0); lcd.print("TERRARIA v2.0");
  lcd.setCursor(1, 1); lcd.print("Agrotech Monitor");
  lcd.setCursor(0, 2); lcd.print("LittleFS + WebServer");
  lcd.setCursor(0, 3); lcd.print("Inisialisasi...");
  delay(2000);
  Serial.println("[INIT] LCD OK");

  /* ── LittleFS + load config ── */
  loadConfig();

  /* ── DHT21 ── */
  dht.begin();
  Serial.println("[INIT] DHT21 OK");

  /* ── WiFi ── */
  connectWiFi();

  /* ── ThingSpeak ── */
  ThingSpeak.begin(wifiClient);
  Serial.println("[INIT] ThingSpeak OK");

  /* ── Web Server ── */
  setupWebServer();

  /* ── First sensor read ── */
  delay(2500); // DHT21 butuh ~2 detik warm-up
  readSensors();
  autoControl();
  updateLCD();

  Serial.println("\n[INIT] Setup selesai!");
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[INIT] Dashboard: http://%s/\n", WiFi.localIP().toString().c_str());
    Serial.printf("[INIT] API relay: GET http://%s/api/relay?ch=1&val=1\n\n",
      WiFi.localIP().toString().c_str());
  }
}

/* ═══════════════════════════════════════════════════════
   🔄  LOOP
   ═══════════════════════════════════════════════════════ */
void loop() {
  unsigned long now = millis();

  /* ── Handle HTTP requests (web dashboard & API) ── */
  server.handleClient();

  /* ── Auto reconnect WiFi ── */
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Terputus, reconnecting...");
    WiFi.reconnect();
    delay(3000);
    return;
  }

  /* ── Baca sensor + kontrol otomatis ── */
  if (now - tLastSensor >= T_SENSOR) {
    tLastSensor = now;
    readSensors();
    autoControl();
  }

  /* ── Refresh LCD ── */
  if (now - tLastLCD >= T_LCD) {
    tLastLCD = now;
    updateLCD();
  }

  /* ── Upload sensor ke ThingSpeak ── */
  if (now - tLastUpload >= T_UPLOAD) {
    tLastUpload = now;
    tsUpload();
  }
}

/*
 * ══════════════════════════════════════════════════════════
 *   WIRING RINGKAS — Wemos D1 R32
 * ══════════════════════════════════════════════════════════
 *
 *  DHT21 (AM2301):
 *    VCC  → 3.3V
 *    DATA → GPIO17 + resistor 10kΩ pull-up ke 3.3V
 *    GND  → GND
 *
 *  Soil Moisture (Kapasitif Analog):
 *    VCC  → 3.3V
 *    GND  → GND
 *    AOUT → GPIO34
 *
 *  Relay 4-Channel (aktif LOW, supply 5V):
 *    VCC  → 5V
 *    GND  → GND
 *    IN1  → GPIO25 → Kipas (auto: Suhu > 30°C)
 *    IN4  → GPIO26 → Pompa (auto: Soil < 35%)
 *    IN2, IN3 tidak dipakai — pastikan HIGH atau tidak diconnect
 *
 *  LCD I2C 20×4:
 *    VCC  → 5V
 *    GND  → GND
 *    SDA  → GPIO21
 *    SCL  → GPIO22
 *
 * ══════════════════════════════════════════════════════════
 */
