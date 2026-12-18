#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <ESP32Servo.h>

// ==========================================
// 1. KREDENSIAL WI-FI & URL SERVER LARAVEL
// ==========================================
const char* WIFI_SSID = "Redmi Note 12";
const char* WIFI_PASS = "88888888";

// Pilih salah satu URL tujuan (beri // pada yang tidak dipakai):
const char* SERVER_SYNC_URL = "http://172.30.4.111:8000/api/balance/sync"; // Lokal
// const char* SERVER_SYNC_URL = "https://GANTI-LINK-NGROK.ngrok-free.app/api/balance/sync"; // Remote ngrok

// ==========================================
// 2. KONFIGURASI 3 SERVO PINTU AIR (G12, G13, G14)
// ==========================================
Servo pintuAbu;    // Index 0: Petak 1 (Hulu)   - G12 [Prioritas 3]
Servo pintuHitam;  // Index 1: Petak 2 (Tengah) - G13 [Prioritas 2]
Servo pintuPutih;  // Index 2: Petak 3 (Hilir)  - G14 [Prioritas 1]

// Pintu 1 (Abu): Samakan arahnya dulu (10 = Tutup, 135 = Naik Tinggi)
// *Catatan: Jika posisi bodi servo Pintu 1 terpasang menghadap berlawanan
//  dan masih turun saat dibuka, ganti menjadi: tutupAbu = 145, angkatAbu = 35;
const int tutupAbu  = 10,  angkatAbu = 135;

// Pintu 2 (Hitam) & Pintu 3 (Putih): Naikkan angkat dari 90 ke 135
const int tutup     = 10,  angkat    = 135;
bool pintuBuka[3]   = {false, false, false};

// ==========================================
// 3. RELAY POMPA (G27), ULTRASONIK (G26/G25) & BUZZER (G23)
// ==========================================
const int PIN_RELAY  = 27; // Active-LOW
const int RELAY_ON   = LOW;
const int RELAY_OFF  = HIGH;
unsigned long durasiPompaAktifMs = 10000;

const int PIN_TRIG   = 26;
const int PIN_ECHO   = 25;
const int PIN_BUZZER = 23;

// Kalibrasi Jarak Ultrasonik ke Permukaan Air:
// 13 cm = Kosong (0%) | ~6 cm = Pertengahan | 3 cm = Penuh (100%)
const float JARAK_KOSONG_CM  = 13.0;
const float JARAK_PENUH_CM   = 3.0;
const float BATAS_KOSONG_CM  = 12.0; // >= 12.0 cm (sekitar 13 cm) -> KOSONG
const float BATAS_TENGAH_MAX = 7.5;  // 3.8 - 7.5 cm (sekitar 6 cm) -> PERTENGAHAN
const float BATAS_PENUH_CM   = 3.5;  // <= 3.5 cm (sekitar 3 cm)  -> PENUH

// ==========================================
// 4. SENSOR SOIL (G34, G36, G39) & WATER LEVEL (G32, G33, G35)
// ==========================================
const int PIN_SOIL[3]  = {36, 39, 34};
const int PIN_WATER[3] = {32, 35, 33};

const int SOIL_KERING_RAW       = 4050;
const int SOIL_BASAH_RAW        = 1400;
const int BATAS_SOIL_KERING_PCT = 40;

const int AIR_KOSONG_RAW     = 150;
const int AIR_PENUH_RAW      = 2350;
const float TINGGI_STRIP_CM  = 4.0;
const float BATAS_AIR_ADA_CM = 0.5;

// ==========================================
// 5. VARIABEL STATUS & SINKRONISASI
// ==========================================
bool modeOtomatis    = true;
bool pompaNyala      = false;
bool perluSyncSegera = false;
int zonaAktif        = -1;
int lastCmdId        = -1;

// Pelacak status level air agar buzzer hanya bunyi saat berpindah status
// 0 = KOSONG (13cm), 1 = RENDAH, 2 = PERTENGAHAN (6cm), 3 = PENUH (3cm)
int statusLevelPrev  = -1;

// Antrean DSS LP
bool dssBerjalan      = false;
int dssZonaSekarang   = -1;
int dssDurasiDetik[3] = {0, 0, 0};

float jarakTandon      = -1.0;
float tinggiAirTandon  = 0.0;
float tinggiSebelumnya = -1.0;
String arahAliran      = "STABIL";

int pctSoil[3]         = {0, 0, 0};
float cmWater[3]       = {0.0, 0.0, 0.0};
String logTerakhir     = "Inisialisasi pintu air selesai.";

unsigned long waktuMulaiPompa  = 0;
unsigned long waktuJedaSelesai = 0;
unsigned long tSensor          = 0;
unsigned long tSync            = 0;

// ==========================================
// 6. FUNGSI NADA BUZZER BERBEDA
// ==========================================
void nadaBuzzer(int freqHz, int durasiMs) {
  if (freqHz <= 0) {
    delay(durasiMs);
    return;
  }
  long halfPeriodUs = 500000L / freqHz;
  long cycles = ((long)durasiMs * 1000L) / (halfPeriodUs * 2);
  for (long i = 0; i < cycles; i++) {
    digitalWrite(PIN_BUZZER, HIGH);
    delayMicroseconds(halfPeriodUs);
    digitalWrite(PIN_BUZZER, LOW);
    delayMicroseconds(halfPeriodUs);
  }
  digitalWrite(PIN_BUZZER, LOW);
  yield();
}

// Bunyi 1: KOSONG (~13 cm) -> Nada turun panjang "hiiiiiuuuuuuuuuu..." (±3,5 detik)
void bunyiAirKosong() {
  for (int freq = 1600; freq >= 350; freq -= 10) {
    nadaBuzzer(freq, 28);
  }
  digitalWrite(PIN_BUZZER, LOW);
}

// Bunyi 2: PERTENGAHAN (~6 cm) -> 2 ketukan pendek "bip-bip"
void bunyiAirTengah() {
  nadaBuzzer(1300, 90);
  delay(70);
  nadaBuzzer(1300, 90);
  digitalWrite(PIN_BUZZER, LOW);
}

// Bunyi 3: PENUH (~3 cm) -> 3 nada naik "tu-tu-tiiit!" (1x saja)
void bunyiAirPenuh() {
  nadaBuzzer(1100, 80);
  delay(50);
  nadaBuzzer(1500, 80);
  delay(50);
  nadaBuzzer(2100, 220);
  digitalWrite(PIN_BUZZER, LOW);
}

// ==========================================
// 7. FUNGSI AKTUATOR & PEMBACAAN SENSOR
// ==========================================
String namaZona(int z) {
  if (z == 0) return "Petak 1 (Hulu - Abu)";
  if (z == 1) return "Petak 2 (Tengah - Hitam)";
  return "Petak 3 (Hilir - Putih)";
}

void aturPintu(int zona, bool buka) {
  if (zona < 0 || zona > 2) return;
  pintuBuka[zona] = buka;
  if (zona == 0) pintuAbu.write(buka ? angkatAbu : tutupAbu);
  else if (zona == 1) pintuHitam.write(buka ? angkat : tutup);
  else if (zona == 2) pintuPutih.write(buka ? angkat : tutup);
}

void bukaSemuaPintu() {
  aturPintu(0, true); delay(150);
  aturPintu(1, true); delay(150);
  aturPintu(2, true);
}

void tutupSemuaPintu() {
  aturPintu(0, false); delay(150);
  aturPintu(1, false); delay(150);
  aturPintu(2, false);
}

void setPompa(bool nyala) {
  pompaNyala = nyala;
  digitalWrite(PIN_RELAY, nyala ? RELAY_ON : RELAY_OFF);
}

float bacaJarakUltrasonik() {
  float total = 0;
  int valid = 0;
  for (int i = 0; i < 4; i++) {
    digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(2);
    digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
    digitalWrite(PIN_TRIG, LOW);
    long durasi = pulseIn(PIN_ECHO, HIGH, 35000);
    if (durasi > 0) {
      total += (durasi * 0.0343) / 2.0;
      valid++;
    }
    delay(10);
  }
  return (valid == 0) ? -1.0 : (total / valid);
}

int hitungPersenSoil(int raw) {
  return constrain(map(raw, SOIL_KERING_RAW, SOIL_BASAH_RAW, 0, 100), 0, 100);
}

float hitungTinggiAirCm(int raw) {
  if (raw <= AIR_KOSONG_RAW) return 0.0;
  float cm = ((float)(raw - AIR_KOSONG_RAW) / (AIR_PENUH_RAW - AIR_KOSONG_RAW)) * TINGGI_STRIP_CM;
  return (cm > TINGGI_STRIP_CM) ? TINGGI_STRIP_CM : cm;
}

void mulaiTahapDss(int z) {
  while (z < 3 && dssDurasiDetik[z] <= 0) z++;

  if (z >= 3) {
    dssBerjalan = false;
    dssZonaSekarang = -1;
    zonaAktif = -1;
    setPompa(false);
    tutupSemuaPintu();
    logTerakhir = "[DSS LP] Pembagian air 3 zona selesai!";
    perluSyncSegera = true;
    return;
  }

  if (jarakTandon <= 0 || jarakTandon >= BATAS_KOSONG_CM) {
    dssBerjalan = false;
    setPompa(false);
    tutupSemuaPintu();
    logTerakhir = "[DSS LP] Dihentikan: Air bendungan kosong!";
    perluSyncSegera = true;
    return;
  }

  dssZonaSekarang = z;
  zonaAktif = z;
  tutupSemuaPintu();
  aturPintu(z, true);
  delay(350);
  durasiPompaAktifMs = (unsigned long)dssDurasiDetik[z] * 1000UL;
  setPompa(true);
  waktuMulaiPompa = millis();
  logTerakhir = "[DSS LP] Mengalirkan " + namaZona(z) + " (" + String(dssDurasiDetik[z]) + "s)...";
  perluSyncSegera = true;
}

void jalankanPerintah(String act, int gate, int param, JsonArray durasiArr) {
  Serial.println(">>> EKSEKUSI [WEB]: " + act + " | gate=" + String(gate) + " | param=" + String(param));

  if (act == "run_dss") {
    modeOtomatis = false;
    setPompa(false);
    tutupSemuaPintu();
    for (int i = 0; i < 3; i++) dssDurasiDetik[i] = durasiArr[i] | 0;
    dssBerjalan = true;
    mulaiTahapDss(0);
    return;
  }

  dssBerjalan = false;
  dssZonaSekarang = -1;

  if (act == "toggle_mode" || act == "auto" || act == "manual") {
    if (act == "auto") modeOtomatis = true;
    else if (act == "manual") modeOtomatis = false;
    else modeOtomatis = !modeOtomatis;

    setPompa(false);
    tutupSemuaPintu();
    zonaAktif = -1;
    waktuJedaSelesai = millis() + 1500;
    logTerakhir = "[WEB] Mode diubah ke " + String(modeOtomatis ? "OTOMATIS (Prioritas Hilir)" : "MANUAL");
  }
  else if (act == "toggle_gate" && gate >= 0 && gate <= 2) {
    modeOtomatis = false;
    aturPintu(gate, !pintuBuka[gate]);
    logTerakhir = "[MANUAL] " + namaZona(gate) + (pintuBuka[gate] ? " DIBUKA" : " DITUTUP");
  }
  else if (act == "open_gate") {
    modeOtomatis = false;
    if (gate == 99) {
      bukaSemuaPintu();
      logTerakhir = "[MANUAL] Semua pintu (Hulu, Tengah, Hilir) DIBUKA.";
    } else if (gate >= 0 && gate <= 2) {
      aturPintu(gate, true);
      logTerakhir = "[MANUAL] " + namaZona(gate) + " DIBUKA.";
    }
  }
  else if (act == "close_gate") {
    modeOtomatis = false;
    if (gate == 99) {
      tutupSemuaPintu();
      logTerakhir = "[MANUAL] Semua pintu DITUTUP.";
    } else if (gate >= 0 && gate <= 2) {
      aturPintu(gate, false);
      logTerakhir = "[MANUAL] " + namaZona(gate) + " DITUTUP.";
    }
  }
  else if (act == "pump_10s" || act == "pump_custom") {
    modeOtomatis = false;
    int detik = (param > 0 && param <= 60) ? param : 10;
    if (jarakTandon > 0 && jarakTandon < BATAS_KOSONG_CM) {
      durasiPompaAktifMs = (unsigned long)detik * 1000UL;
      setPompa(true);
      zonaAktif = -1;
      waktuMulaiPompa = millis();
      logTerakhir = "[MANUAL] Pompa menyala selama " + String(detik) + " detik...";
    } else {
      bunyiAirKosong();
      logTerakhir = "[MANUAL] Gagal: Air bendungan kosong (~13 cm)!";
    }
  }
  else if (act == "irrigate_zone" && gate >= 0 && gate <= 2) {
    modeOtomatis = false;
    int detik = (param > 0 && param <= 60) ? param : 10;
    if (jarakTandon > 0 && jarakTandon < BATAS_KOSONG_CM) {
      tutupSemuaPintu();
      aturPintu(gate, true);
      delay(350);
      zonaAktif = gate;
      durasiPompaAktifMs = (unsigned long)detik * 1000UL;
      setPompa(true);
      waktuMulaiPompa = millis();
      logTerakhir = "[MANUAL] Menyiram " + namaZona(gate) + " selama " + String(detik) + " detik...";
    } else {
      bunyiAirKosong();
      logTerakhir = "[MANUAL] Gagal siram: Air bendungan kosong!";
    }
  }
  else if (act == "stop_all") {
    modeOtomatis = false;
    setPompa(false);
    tutupSemuaPintu();
    zonaAktif = -1;
    logTerakhir = "[MANUAL] STOP DARURAT & TUTUP SEMUA PINTU.";
  }

  perluSyncSegera = true;
}

// ==========================================
// 8. SINKRONISASI HTTP / HTTPS KE SERVER WEB
// ==========================================
void sinkronWeb() {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    return;
  }

  String url = String(SERVER_SYNC_URL);
  bool pakaiHttps = url.startsWith("https://");

  WiFiClientSecure clientHttps;
  WiFiClient clientHttp;
  HTTPClient http;

  if (pakaiHttps) {
    clientHttps.setInsecure();
    http.begin(clientHttps, url);
  } else {
    http.begin(clientHttp, url);
  }

  http.setReuse(false);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("ngrok-skip-browser-warning", "true");
  http.setTimeout(5000);

  bool valid    = (jarakTandon > 0);
  bool isKosong = (!valid || jarakTandon >= BATAS_KOSONG_CM);
  bool isPenuh  = (valid && jarakTandon <= BATAS_PENUH_CM);
  bool isTengah = (valid && !isPenuh && jarakTandon <= BATAS_TENGAH_MAX);

  // Skala 13 cm (0%) sampai 3 cm (100%) -> Kolom air efektif 10 cm
  float kolomAir = valid ? constrain(JARAK_KOSONG_CM - jarakTandon, 0.0, (JARAK_KOSONG_CM - JARAK_PENUH_CM)) : 0.0;
  int persenTandon = valid ? (int)round((kolomAir / (JARAK_KOSONG_CM - JARAK_PENUH_CM)) * 100.0) : 0;

  String stTandon = "TERISI RENDAH";
  if (!valid) stTandon = "SENSOR ERROR";
  else if (isKosong) stTandon = "PERINGATAN: AIR KOSONG (13 cm)!";
  else if (isPenuh)  stTandon = "PERINGATAN: BENDUNGAN PENUH (3 cm)!";
  else if (isTengah) stTandon = "PERTENGAHAN (~6 cm)";

  int sisaDetik = 0;
  if (pompaNyala) {
    long sisa = (long)durasiPompaAktifMs - (long)(millis() - waktuMulaiPompa);
    sisaDetik = (sisa > 0) ? (sisa / 1000) + 1 : 0;
  }

  JsonDocument doc;
  doc["jarak"]        = valid ? round(jarakTandon * 10) / 10.0 : 0;
  doc["tinggiAir"]    = round(kolomAir * 10) / 10.0;
  doc["persenTandon"] = persenTandon;
  doc["aliran"]       = arahAliran;
  doc["statusTandon"] = stTandon;
  doc["isHabis"]      = isKosong;
  doc["isTengah"]     = isTengah;
  doc["isLuber"]      = isPenuh;
  doc["modeOtomatis"] = modeOtomatis;
  doc["pompaNyala"]   = pompaNyala;
  doc["sisaDetik"]    = sisaDetik;
  doc["zonaAktif"]    = zonaAktif;
  doc["log"]          = logTerakhir;

  JsonArray petak = doc["petak"].to<JsonArray>();
  for (int i = 0; i < 3; i++) {
    JsonObject p = petak.add<JsonObject>();
    p["nama"]       = namaZona(i);
    p["soil"]       = pctSoil[i];
    p["soilKering"] = (pctSoil[i] < BATAS_SOIL_KERING_PCT);
    p["water"]      = round(cmWater[i] * 10) / 10.0;
    p["waterAda"]   = (cmWater[i] >= BATAS_AIR_ADA_CM);
    p["pintuBuka"]  = pintuBuka[i];
  }

  String jsonBody;
  serializeJson(doc, jsonBody);

  int httpCode = http.POST(jsonBody);
  if (httpCode == 200) {
    perluSyncSegera = false;
    String respon = http.getString();
    JsonDocument resDoc;
    if (!deserializeJson(resDoc, respon)) {
      int cmdId  = resDoc["cmd_id"]    | 0;
      String act = resDoc["action"]    | "";
      int gate   = resDoc["gate"]      | -1;
      int param  = resDoc["cmd_param"] | 10;
      JsonArray durasiArr = resDoc["durasi_zona"].as<JsonArray>();

      if (lastCmdId == -1) {
        lastCmdId = cmdId;
      } else if (cmdId > lastCmdId && act != "") {
        lastCmdId = cmdId;
        jalankanPerintah(act, gate, param, durasiArr);
      }
    }
    Serial.println("[WEB] Sync OK | Jarak: " + String(jarakTandon, 1) + "cm (" + String(persenTandon) + "%)");
  } else {
    Serial.println("[WEB] Gagal Sync! HTTP Code: " + String(httpCode));
  }
  http.end();
}

// ==========================================
// 9. SETUP & LOOP UTAMA
// ==========================================
void setup() {
  Serial.begin(115200);

  digitalWrite(PIN_RELAY, RELAY_OFF);
  pinMode(PIN_RELAY, OUTPUT);
  pompaNyala = false;

  ESP32PWM::allocateTimer(0);
  ESP32PWM::allocateTimer(1);
  ESP32PWM::allocateTimer(2);
  ESP32PWM::allocateTimer(3);

  pintuAbu.setPeriodHertz(50);
  pintuHitam.setPeriodHertz(50);
  pintuPutih.setPeriodHertz(50);

  pintuAbu.attach(12, 544, 2400);
  pintuHitam.attach(13, 544, 2400);
  pintuPutih.attach(14, 544, 2400);

  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);

  // Tahap Awal: Buka semua pintu servo lalu tutup kembali
  Serial.println("[INIT] Membuka semua pintu servo...");
  bukaSemuaPintu();
  delay(1200);
  Serial.println("[INIT] Menutup kembali semua pintu servo...");
  tutupSemuaPintu();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(200);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Menghubungkan WiFi " + String(WIFI_SSID));

  int percobaan = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    percobaan++;
    if (percobaan >= 20) {
      percobaan = 0;
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
  }
  Serial.println("\nWiFi Terhubung! IP ESP32: " + WiFi.localIP().toString());
  waktuJedaSelesai = millis() + 2000;
}

void loop() {
  unsigned long now = millis();

  // 1. MATIKAN POMPA OTOMATIS SETELAH DURASI SELESAI
  if (pompaNyala && (now - waktuMulaiPompa >= durasiPompaAktifMs)) {
    setPompa(false);
    delay(250);

    if (dssBerjalan) {
      aturPintu(dssZonaSekarang, false);
      delay(300);
      mulaiTahapDss(dssZonaSekarang + 1);
    } else {
      if (zonaAktif >= 0) {
        aturPintu(zonaAktif, false);
        logTerakhir = "Selesai menyiram " + namaZona(zonaAktif) + ". Mengecek prioritas berikutnya...";
      } else {
        logTerakhir = "Pompa manual selesai.";
      }
      zonaAktif = -1;
      waktuJedaSelesai = millis() + 2500;
      perluSyncSegera = true;
    }
  }

  // 2. PEMBACAAN ULTRASONIK (13cm Kosong | 6cm Tengah | 3cm Penuh) & LOGIKA PETAK
  if (now - tSensor >= 800) {
    tSensor = now;
    jarakTandon = bacaJarakUltrasonik();
    bool valid  = (jarakTandon > 0);

    bool isKosong = (!valid || jarakTandon >= BATAS_KOSONG_CM);
    bool isPenuh  = (valid && jarakTandon <= BATAS_PENUH_CM);
    bool isTengah = (valid && !isPenuh && jarakTandon <= BATAS_TENGAH_MAX);

    tinggiAirTandon = valid ? constrain(JARAK_KOSONG_CM - jarakTandon, 0.0, 10.0) : 0.0;

    // Tentukan status level saat ini: 0 = KOSONG, 2 = TENGAH, 3 = PENUH, 1 = RENDAH
    int statusLevelNow = 1;
    if (isKosong) statusLevelNow = 0;
    else if (isPenuh) statusLevelNow = 3;
    else if (isTengah) statusLevelNow = 2;

    // Buzzer bunyi saat berpindah status level
    if (statusLevelNow != statusLevelPrev) {
      if (statusLevelNow == 0) {
        logTerakhir = "PERINGATAN: Air kosong (jarak " + String(jarakTandon, 1) + " cm). Silakan isi air!";
        bunyiAirKosong(); // Bunyi "hiiiiiuuuuuuuuuu..." panjang (±3,5 detik)
      } 
      else if (statusLevelNow == 2) {
        logTerakhir = "INFO: Air mencapai batas tengah (" + String(jarakTandon, 1) + " cm).";
        bunyiAirTengah(); // Bunyi "bip-bip" singkat di sekitar 6 cm
      } 
      else if (statusLevelNow == 3) {
        logTerakhir = "PERINGATAN: Bendungan PENUH (" + String(jarakTandon, 1) + " cm / 100%)! Stop pengisian.";
        bunyiAirPenuh(); // Bunyi "tu-tu-tiiit!" singkat di 3 cm
      } 
      else if (statusLevelPrev == 0 && statusLevelNow == 1) {
        waktuJedaSelesai = millis() + 2500;
        logTerakhir = "Air mulai terisi (" + String(jarakTandon, 1) + " cm). Mengecek petak...";
      }

      statusLevelPrev = statusLevelNow;
      perluSyncSegera = true;
    }

    // Stop darurat jika saat menyiram air habis
    if (pompaNyala && isKosong) {
      setPompa(false);
      tutupSemuaPintu();
      dssBerjalan = false;
      zonaAktif = -1;
      logTerakhir = "STOP DARURAT: Air bendungan kosong!";
      perluSyncSegera = true;
    }

    // Hitung arah aliran
    if (valid) {
      if (tinggiSebelumnya < 0) tinggiSebelumnya = tinggiAirTandon;
      float selisih = tinggiAirTandon - tinggiSebelumnya;
      if (selisih >= 0.3) arahAliran = "DIISI (+)";
      else if (selisih <= -0.3) arahAliran = "DIBUANG (-)";
      else arahAliran = "STABIL";
      tinggiSebelumnya = tinggiAirTandon;
    }

    // Baca sensor 3 petak (Soil & Water Level)
    for (int i = 0; i < 3; i++) {
      pctSoil[i] = hitungPersenSoil(analogRead(PIN_SOIL[i]));
      cmWater[i] = hitungTinggiAirCm(analogRead(PIN_WATER[i]));
    }

    // MODE OTOMATIS: PRIORITAS HILIR (Servo 3) -> TENGAH (Servo 2) -> HULU (Servo 1)
    if (modeOtomatis && !dssBerjalan && !pompaNyala && (millis() > waktuJedaSelesai) && !isKosong) {
      for (int i = 2; i >= 0; i--) {
        bool levelKurang = (cmWater[i] < BATAS_AIR_ADA_CM);
        bool tanahKurang = (pctSoil[i] < BATAS_SOIL_KERING_PCT);

        if (levelKurang && tanahKurang) {
          zonaAktif = i;
          durasiPompaAktifMs = 10000;
          aturPintu(zonaAktif, true);
          delay(400);
          setPompa(true);
          waktuMulaiPompa = millis();
          logTerakhir = "[OTOMATIS · PRIORITAS] " + namaZona(i) + " kosong & kurang air -> Menyiram 10s...";
          perluSyncSegera = true;
          break;
        }
      }
    }
  }

  // 3. SINKRONISASI DATA KE WEB
  if (perluSyncSegera || (now - tSync >= 1200)) {
    tSync = now;
    sinkronWeb();
  }
}