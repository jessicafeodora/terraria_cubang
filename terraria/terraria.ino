/*
 * ╔══════════════════════════════════════════════════════════════╗
 * ║           TERRARIA — Agrotech Monitoring System              ║
 * ║              Firmware untuk Wemos D1 R32 (ESP32)             ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  Komponen:                                                   ║
 * ║   • Wemos D1 R32 (ESP32 chip, form factor Arduino Uno)       ║
 * ║   • DHT21 (AM2301) — Suhu & Kelembaban Udara                 ║
 * ║   • Sensor Kapasitif Kelembaban Tanah (Analog)               ║
 * ║   • Relay 4-Channel (aktif LOW)                              ║
 * ║     ├─ CH1 → IN1 → Kipas Pendingin                           ║
 * ║     └─ CH2 → IN2 → Pompa Air                                 ║
 * ║   • LCD I2C 20×4                                             ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  ThingSpeak Fields:                                          ║
 * ║   field1 = Kelembaban Tanah (%)                              ║
 * ║   field2 = Suhu Udara (°C)                                   ║
 * ║   field3 = CMD Relay 1 / Kipas (0=OFF, 1=ON)                 ║
 * ║   field4 = CMD Relay 2 / Pompa (0=OFF, 1=ON)                 ║
 * ╠══════════════════════════════════════════════════════════════╣
 * ║  Mapping Pin Wemos D1 R32:                                   ║
 * ║   Label Silk  │  GPIO ESP32                                  ║
 * ║   ────────────┼─────────────────                             ║
 * ║   D0          │  GPIO 26                                     ║
 * ║   D1 (SCL)    │  GPIO 22  ← LCD SCL                          ║
 * ║   D2 (SDA)    │  GPIO 21  ← LCD SDA                          ║
 * ║   D3          │  GPIO 17  ← DHT21                            ║
 * ║   D4          │  GPIO 16                                     ║
 * ║   D5          │  GPIO 18  ← Relay CH1 (Kipas)               ║
 * ║   D6          │  GPIO 19  ← Relay CH2 (Pompa)               ║
 * ║   D7          │  GPIO 23                                     ║
 * ║   D8          │  GPIO 5                                      ║
 * ║   A0          │  GPIO 2   ← Soil Moisture (ADC)             ║
 * ╚══════════════════════════════════════════════════════════════╝
 *
 *  Library (install via Library Manager Arduino IDE):
 *   • DHT sensor library  — Adafruit
 *   • Adafruit Unified Sensor
 *   • ThingSpeak           — MathWorks
 *   • LiquidCrystal I2C   — Frank de Brabander
 *
 *  Board Manager:
 *   Tambahkan URL: https://dl.espressif.com/dl/package_esp32_index.json
 *   Pilih board  : "WEMOS D1 MINI ESP32" atau "ESP32 Dev Module"
 */

#include <Arduino.h>
#include <WiFi.h>
#include <ThingSpeak.h>
#include <DHT.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

/* ═══════════════════════════════════════════════════════
   ⚙  KONFIGURASI — Sesuaikan dengan setup kamu
   ═══════════════════════════════════════════════════════ */

// WiFi
const char* WIFI_SSID     = "nama_wifi_kamu";
const char* WIFI_PASS     = "password_wifi_kamu";

// ThingSpeak
unsigned long TS_CHANNEL  = 3403064;             // Channel ID (angka)
const char*   TS_WR_KEY   = "MPTKUKR7MQONKJIG";   // Write API Key
const char*   TS_RD_KEY   = "NYVNF2XEU94DDSTE";   // Read  API Key

/* ═══════════════════════════════════════════════════════
   📌  PIN — Wemos D1 R32
   ═══════════════════════════════════════════════════════ */

// Sensor
#define PIN_SOIL     2    // A0 di silk screen = GPIO2 (ADC1_CH2)
#define PIN_DHT      17   // D3 di silk screen = GPIO17

// Relay (aktif LOW: LOW = nyala, HIGH = mati)
#define PIN_REL_FAN  18   // D5 → Relay CH1 → Kipas
#define PIN_REL_PMP  19   // D6 → Relay CH2 → Pompa
#define PIN_REL_3    23   // D7 → Relay CH3 → cadangan
#define PIN_REL_4    5    // D8 → Relay CH4 → cadangan

// LCD I2C — D1(SCL)=GPIO22, D2(SDA)=GPIO21 (default Wire ESP32)
#define LCD_ADDR  0x27
#define LCD_COLS  20
#define LCD_ROWS  4

/* ═══════════════════════════════════════════════════════
   🔢  KALIBRASI SENSOR TANAH
   Cara kalibrasi:
     1. Buka Serial Monitor (115200 baud)
     2. Taruh sensor di udara → catat nilai "Raw ADC"
        → masukkan ke SOIL_DRY
     3. Celup sensor ke air → catat nilai "Raw ADC"
        → masukkan ke SOIL_WET
     4. Upload ulang
   ═══════════════════════════════════════════════════════ */
const int SOIL_DRY = 3300;  // ADC saat sensor kering di udara
const int SOIL_WET = 1000;  // ADC saat sensor terendam air

/* ═══════════════════════════════════════════════════════
   🎯  THRESHOLD KONTROL OTOMATIS
   ═══════════════════════════════════════════════════════ */
const float TEMP_FAN_ON    = 30.0f;  // °C  — kipas ON  jika suhu  > nilai ini
const float SOIL_PUMP_ON   = 35.0f;  // %   — pompa ON jika tanah < nilai ini

/* ═══════════════════════════════════════════════════════
   ⏱  INTERVAL (milliseconds)
   ═══════════════════════════════════════════════════════ */
const unsigned long T_SENSOR   =  2000;   // baca sensor
const unsigned long T_LCD      =  3500;   // refresh LCD
const unsigned long T_UPLOAD   = 20000;   // upload ke ThingSpeak  (min 15 detik)
const unsigned long T_CMD      = 18000;   // baca perintah dari ThingSpeak

/* ═══════════════════════════════════════════════════════
   📦  OBJEK
   ═══════════════════════════════════════════════════════ */
DHT                dht(PIN_DHT, DHT21);
LiquidCrystal_I2C  lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);
WiFiClient         wifiClient;

/* ═══════════════════════════════════════════════════════
   💾  STATE
   ═══════════════════════════════════════════════════════ */
struct Sensor {
  float soil   = 0.0f;   // kelembaban tanah %
  float temp   = 0.0f;   // suhu udara °C
  float humid  = 0.0f;   // kelembaban udara %
  bool  valid  = false;  // apakah pembacaan DHT valid
};

struct Relay {
  bool fan  = false;
  bool pump = false;
};

Sensor data;
Relay  rel;

// Flag manual override dari ThingSpeak
bool fanOverride  = false;
bool pumpOverride = false;

// Timers
unsigned long tLastSensor = 0;
unsigned long tLastLCD    = 0;
unsigned long tLastUpload = 0;
unsigned long tLastCmd    = 0;

uint8_t lcdPage = 0; // rotasi halaman LCD

/* ═══════════════════════════════════════════════════════
   🔧  RELAY HELPER
   ═══════════════════════════════════════════════════════ */
void fanSet(bool on, const char* src = "AUTO") {
  rel.fan = on;
  digitalWrite(PIN_REL_FAN, on ? LOW : HIGH);
  Serial.printf("[RELAY] Kipas %s [%s]\n", on ? "ON" : "OFF", src);
}

void pumpSet(bool on, const char* src = "AUTO") {
  rel.pump = on;
  digitalWrite(PIN_REL_PMP, on ? LOW : HIGH);
  Serial.printf("[RELAY] Pompa %s [%s]\n", on ? "ON" : "OFF", src);
}

/* ═══════════════════════════════════════════════════════
   🌱  BACA SENSOR
   ═══════════════════════════════════════════════════════ */
void readSensors() {
  /* Tanah — ADC analog */
  int raw  = analogRead(PIN_SOIL);
  float pct = (float)(SOIL_DRY - raw) / (float)(SOIL_DRY - SOIL_WET) * 100.0f;
  data.soil = constrain(pct, 0.0f, 100.0f);

  /* DHT21 */
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  if (!isnan(t) && !isnan(h)) {
    data.temp   = t;
    data.humid  = h;
    data.valid  = true;
  } else {
    Serial.println("[WARN] Gagal baca DHT21 — sensor mungkin belum siap");
    data.valid = false;
  }

  Serial.printf("[SENSOR] Tanah: %.1f%% | Suhu: %.1f°C | RH: %.1f%% | Raw ADC: %d\n",
                data.soil, data.temp, data.humid, raw);
}

/* ═══════════════════════════════════════════════════════
   🤖  KONTROL OTOMATIS
   ═══════════════════════════════════════════════════════ */
void autoControl() {
  /* Kipas — hanya jika tidak ada override manual */
  if (!fanOverride) {
    bool target = (data.valid && data.temp > TEMP_FAN_ON);
    if (target != rel.fan) fanSet(target, "AUTO");
  }

  /* Pompa */
  if (!pumpOverride) {
    bool target = (data.soil < SOIL_PUMP_ON);
    if (target != rel.pump) pumpSet(target, "AUTO");
  }
}

/* ═══════════════════════════════════════════════════════
   ☁  THINGSPEAK — UPLOAD DATA
   ═══════════════════════════════════════════════════════ */
void tsUpload() {
  if (WiFi.status() != WL_CONNECTED) return;

  ThingSpeak.setField(1, data.soil);
  ThingSpeak.setField(2, data.temp);
  ThingSpeak.setField(3, rel.fan  ? 1 : 0);
  ThingSpeak.setField(4, rel.pump ? 1 : 0);

  int code = ThingSpeak.writeFields(TS_CHANNEL, TS_WR_KEY);
  Serial.printf("[TS] Upload %s (kode %d)\n", code == 200 ? "OK" : "GAGAL", code);
}

/* ═══════════════════════════════════════════════════════
   ☁  THINGSPEAK — BACA PERINTAH
   Konvensi field3/field4 yang dikirim dari Web Dashboard:
     1 = ON  (manual)
     0 = OFF (manual)
   ═══════════════════════════════════════════════════════ */
void tsReadCommands() {
  if (WiFi.status() != WL_CONNECTED) return;

  long f3 = ThingSpeak.readLongField(TS_CHANNEL, 3, TS_RD_KEY);
  long f4 = ThingSpeak.readLongField(TS_CHANNEL, 4, TS_RD_KEY);

  if (ThingSpeak.getLastReadStatus() != TS_OK_SUCCESS) {
    Serial.println("[CMD] Gagal baca ThingSpeak");
    return;
  }

  /* Kipas */
  bool newFan = (f3 == 1);
  if (newFan != rel.fan) {
    fanOverride = true;
    fanSet(newFan, "MANUAL");
  }

  /* Pompa */
  bool newPump = (f4 == 1);
  if (newPump != rel.pump) {
    pumpOverride = true;
    pumpSet(newPump, "MANUAL");
  }

  Serial.printf("[CMD] f3=%ld f4=%ld | Fan=%s(%s) Pump=%s(%s)\n",
                f3, f4,
                rel.fan  ? "ON" : "OFF", fanOverride  ? "M" : "A",
                rel.pump ? "ON" : "OFF", pumpOverride ? "M" : "A");
}

/* ═══════════════════════════════════════════════════════
   📺  UPDATE LCD
   Rotasi 2 halaman:
     Halaman 0 → data sensor
     Halaman 1 → status relay
   ═══════════════════════════════════════════════════════ */
byte degGlyph[8] = { 0b00110,0b01001,0b01001,0b00110,0,0,0,0 };

void updateLCD() {
  lcd.clear();
  lcdPage = (lcdPage + 1) % 2;

  if (lcdPage == 0) {
    /* ── Halaman 1: Sensor ── */
    lcd.setCursor(3, 0);  lcd.print("TERRARIA SYSTEM");
    lcd.setCursor(0, 1);
    lcd.print("Tanah : ");
    lcd.print(data.soil, 1);
    lcd.print(" %   ");

    lcd.setCursor(0, 2);
    lcd.print("Suhu  : ");
    lcd.print(data.temp, 1);
    lcd.write(byte(0));   // simbol derajat
    lcd.print("C  ");

    lcd.setCursor(0, 3);
    if (WiFi.status() == WL_CONNECTED) {
      lcd.print("WiFi OK  ");
      String ip = WiFi.localIP().toString();
      // Tampilkan oktet terakhir agar muat
      int dot = ip.lastIndexOf('.');
      lcd.print(ip.substring(0, dot + 1));
      lcd.print(ip.substring(dot + 1));
    } else {
      lcd.print("WiFi: TERPUTUS      ");
    }

  } else {
    /* ── Halaman 2: Relay ── */
    lcd.setCursor(3, 0);  lcd.print("STATUS AKTUATOR");
    lcd.setCursor(0, 1);
    lcd.print("Kipas : ");
    lcd.print(rel.fan  ? "ON  " : "OFF ");
    lcd.print(fanOverride  ? "[MANUAL]" : "[AUTO]  ");

    lcd.setCursor(0, 2);
    lcd.print("Pompa : ");
    lcd.print(rel.pump ? "ON  " : "OFF ");
    lcd.print(pumpOverride ? "[MANUAL]" : "[AUTO]  ");

    lcd.setCursor(0, 3);
    lcd.print("RH udara: ");
    lcd.print(data.humid, 1);
    lcd.print(" %      ");
  }
}

/* ═══════════════════════════════════════════════════════
   📡  KONEKSI WIFI
   ═══════════════════════════════════════════════════════ */
void connectWiFi() {
  Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);

  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("WiFi Connecting...");
  lcd.setCursor(0, 1); lcd.print(WIFI_SSID);

  WiFi.begin(WIFI_SSID, WIFI_PASS);

  uint8_t attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WiFi] Connected — IP: %s\n",
                  WiFi.localIP().toString().c_str());
    lcd.setCursor(0, 2); lcd.print("Connected!");
    lcd.setCursor(0, 3); lcd.print(WiFi.localIP().toString());
  } else {
    Serial.println("\n[WiFi] GAGAL — mode offline");
    lcd.setCursor(0, 2); lcd.print("GAGAL. Offline mode.");
  }
  delay(2000);
}

/* ═══════════════════════════════════════════════════════
   🚀  SETUP
   ═══════════════════════════════════════════════════════ */
void setup() {
  delay(1000); // Stabilisasi power supply

  Serial.begin(115200);
  Serial.println();
  Serial.println("╔══════════════════════════════╗");
  Serial.println("║  TERRARIA Agrotech System    ║");
  Serial.println("║  Board: Wemos D1 R32 (ESP32) ║");
  Serial.println("╚══════════════════════════════╝");

  /* ── GPIO ── */
  pinMode(PIN_REL_FAN, OUTPUT);  digitalWrite(PIN_REL_FAN, HIGH); // OFF
  pinMode(PIN_REL_PMP, OUTPUT);  digitalWrite(PIN_REL_PMP, HIGH); // OFF
  pinMode(PIN_REL_3,   OUTPUT);  digitalWrite(PIN_REL_3,   HIGH);
  pinMode(PIN_REL_4,   OUTPUT);  digitalWrite(PIN_REL_4,   HIGH);

  /* ── ADC ── */
  analogReadResolution(12);          // 12-bit: 0 – 4095
  analogSetAttenuation(ADC_11db);    // range input 0 – 3.3V

  /* ── LCD ── */
  Wire.begin();  // SDA=GPIO21 SCL=GPIO22
  lcd.init();
  lcd.backlight();
  lcd.createChar(0, degGlyph);

  lcd.setCursor(4, 0); lcd.print("TERRARIA");
  lcd.setCursor(1, 1); lcd.print("Agrotech Monitor");
  lcd.setCursor(0, 2); lcd.print("PSMURO Gunadarma");
  lcd.setCursor(0, 3); lcd.print("Memulai sistem...");
  delay(2000);

  /* ── DHT21 ── */
  dht.begin();
  Serial.println("[INIT] DHT21 OK");

  /* ── WiFi & ThingSpeak ── */
  connectWiFi();
  ThingSpeak.begin(wifiClient);
  Serial.println("[INIT] ThingSpeak OK");

  /* ── Baca sensor pertama kali ── */
  delay(2500); // DHT21 butuh ~2 detik warm-up
  readSensors();
  autoControl();
  updateLCD();

  Serial.println("[INIT] Setup selesai. Masuk loop.\n");
}

/* ═══════════════════════════════════════════════════════
   🔄  LOOP
   ═══════════════════════════════════════════════════════ */
void loop() {
  unsigned long now = millis();

  /* ── Auto reconnect WiFi ── */
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Terputus, reconnecting...");
    WiFi.reconnect();
    delay(3000);
    return;
  }

  /* ── Baca Sensor ── */
  if (now - tLastSensor >= T_SENSOR) {
    tLastSensor = now;
    readSensors();
    autoControl();
  }

  /* ── Update LCD ── */
  if (now - tLastLCD >= T_LCD) {
    tLastLCD = now;
    updateLCD();
  }

  /* ── Upload ThingSpeak ── */
  if (now - tLastUpload >= T_UPLOAD) {
    tLastUpload = now;
    tsUpload();
  }

  /* ── Baca Perintah (manual override dari Web) ── */
  if (now - tLastCmd >= T_CMD) {
    tLastCmd = now;
    tsReadCommands();
  }
}

/*
 * ══════════════════════════════════════════════════════
 *   WIRING DIAGRAM — Wemos D1 R32
 * ══════════════════════════════════════════════════════
 *
 *  DHT21 (AM2301):
 *    Pin 1 (VCC)  → 3.3V
 *    Pin 2 (DATA) → D3 (GPIO17)  + R 10kΩ pull-up ke 3.3V
 *    Pin 4 (GND)  → GND
 *
 *  Sensor Kelembaban Tanah (Kapasitif Analog):
 *    VCC   → 3.3V
 *    GND   → GND
 *    AOUT  → A0 (GPIO2)
 *
 *  Relay 4-Channel (Aktif LOW, VCC=5V):
 *    VCC   → 5V
 *    GND   → GND
 *    IN1   → D5 (GPIO18) — Kipas
 *    IN2   → D6 (GPIO19) — Pompa
 *    IN3   → D7 (GPIO23) — cadangan
 *    IN4   → D8 (GPIO5)  — cadangan
 *
 *  LCD I2C 20×4:
 *    VCC   → 5V
 *    GND   → GND
 *    SDA   → D2 (GPIO21)
 *    SCL   → D1 (GPIO22)
 *
 * ══════════════════════════════════════════════════════
 *   CATATAN GPIO2 (A0) pada Wemos D1 R32
 * ══════════════════════════════════════════════════════
 *   GPIO2 aktif pull-up saat boot (LED onboard).
 *   Pastikan sensor tidak menarik GPIO2 ke LOW saat power-on
 *   agar board bisa boot normal. Jika bermasalah, gunakan
 *   GPIO34/35/36/39 yang merupakan input-only ADC pins.
 *   Ganti #define PIN_SOIL ke 36 dan sambung AOUT ke VP.
 * ══════════════════════════════════════════════════════
 */
