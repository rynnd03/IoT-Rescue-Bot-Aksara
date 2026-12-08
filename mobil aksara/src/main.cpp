#include <Arduino.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <Adafruit_MLX90614.h>
#include <RTClib.h>
#include <ESP32Servo.h>
#include <SPI.h>
#include <SD.h>
#include <time.h>

// ================= KONFIGURASI MQTT & FIREBASE =================
const char* mqtt_server = "broker.hivemq.com";
String namaMobil = "mobil_aksara";

// URL Firebase Realtime Database
const char* firebaseUrl = "https://garudaoperationiot-default-rtdb.asia-southeast1.firebasedatabase.app/missions/team28.json";

// WiFi Access Point + Portal WiFiManager (TANPA PASSWORD)
String apSSID = "mobil_aksara_AP";

WiFiClient espClient;
PubSubClient client(espClient);
WiFiManager wm;

// ================= KONFIGURASI PIN ESP32 =================
// Motor Kiri (L298N)
const int ENA = 25;
const int IN1 = 26;
const int IN2 = 27;

// Motor Kanan (L298N)
const int ENB = 14;
const int IN3 = 32;
const int IN4 = 13;

// Servo Lengan & Capit
const int PIN_SERVO_LENGAN = 16;
const int PIN_SERVO_CAPIT = 17;

// MicroSD Card & Tombol BOOT
const int SD_CS = 5;
const int PIN_BOOT = 0;

// ================= OBJEK SENSOR & AKTUATOR =================
Adafruit_MLX90614 mlx = Adafruit_MLX90614();
bool sensorTersedia = false;

RTC_DS3231 rtc;
bool rtcTersedia = false;
bool waktuNTPValid = false;
unsigned long lastCobaNTP = 0;

Servo servoLengan;
Servo servoCapit;

bool sdTersedia = false;
unsigned long lastTimerTelemetri = 0;

// Variabel kecepatan & arah aktif
int kecepatanMotor = 200;
String arahSekarang = "STOP";

// Variabel bersama antar-Core
volatile float suhuTerkini = 0.0;
volatile bool statusFirebaseOK = false;
volatile bool firebaseDitolak = false;
volatile bool updateStatusFirebase = false;

char jamTerkini[12] = "00:00:00";
String statusSDTerkini = "Tidak Ada";

// ================= FUNGSI KONTROL MOTOR =================
void berhenti() {
  arahSekarang = "STOP";
  digitalWrite(IN1, LOW);
  digitalWrite(IN2, LOW);
  digitalWrite(IN3, LOW);
  digitalWrite(IN4, LOW);
  analogWrite(ENA, 0);
  analogWrite(ENB, 0);
}

void maju() {
  arahSekarang = "MAJU";
  digitalWrite(IN1, HIGH);
  digitalWrite(IN2, LOW);
  digitalWrite(IN3, HIGH);
  digitalWrite(IN4, LOW);
  analogWrite(ENA, kecepatanMotor);
  analogWrite(ENB, kecepatanMotor);
}

void mundur() {
  arahSekarang = "MUNDUR";
  digitalWrite(IN1, LOW);
  digitalWrite(IN2, HIGH);
  digitalWrite(IN3, LOW);
  digitalWrite(IN4, HIGH);
  analogWrite(ENA, kecepatanMotor);
  analogWrite(ENB, kecepatanMotor);
}

void belokKiri() {
  arahSekarang = "KIRI";
  digitalWrite(IN1, LOW);
  digitalWrite(IN2, HIGH);
  digitalWrite(IN3, HIGH);
  digitalWrite(IN4, LOW);
  analogWrite(ENA, kecepatanMotor);
  analogWrite(ENB, kecepatanMotor);
}

void belokKanan() {
  arahSekarang = "KANAN";
  digitalWrite(IN1, HIGH);
  digitalWrite(IN2, LOW);
  digitalWrite(IN3, LOW);
  digitalWrite(IN4, HIGH);
  analogWrite(ENA, kecepatanMotor);
  analogWrite(ENB, kecepatanMotor);
}

// ================= LOGIKA SERIAL & MQTT LOG =================
void kirimLog(String pesan) {
  Serial.println(pesan);

  if (client.connected()) {
    client.publish((namaMobil + "/serial").c_str(), pesan.c_str());
  }
}

// ================= CALLBACK PESAN MQTT MASUK =================
void callback(char* topic, byte* payload, unsigned int length) {
  String topikStr = String(topic);
  String pesan = "";

  for (unsigned int i = 0; i < length; i++) {
    pesan += (char)payload[i];
  }

  pesan.trim();

  if (topikStr == (namaMobil + "/arah")) {
    if (pesan == "MAJU") maju();
    else if (pesan == "MUNDUR") mundur();
    else if (pesan == "KIRI") belokKiri();
    else if (pesan == "KANAN") belokKanan();
    else berhenti();
  }

  else if (topikStr == (namaMobil + "/kecepatan")) {
    kecepatanMotor = constrain(pesan.toInt(), 100, 255);

    if (arahSekarang != "STOP") {
      analogWrite(ENA, kecepatanMotor);
      analogWrite(ENB, kecepatanMotor);
    }
  }

  // ================= SERVO LENGAN =================
  else if (topikStr == (namaMobil + "/lengan")) {
    int sudut = constrain(pesan.toInt(), 0, 180);
    servoLengan.write(sudut);
  }

  // ================= SERVO CAPIT =================
  // Logika dibalik seperti kode sebelumnya
  else if (topikStr == (namaMobil + "/capit")) {
    int sudut = constrain(pesan.toInt(), 0, 180);
    servoCapit.write(180 - sudut);
  }

  else if (topikStr == (namaMobil + "/wifi") && pesan == "RESET") {
    kirimLog("Perintah Reset WiFi diterima. Membuka WiFiManager...");
    delay(500);
    wm.resetSettings();
    ESP.restart();
  }
}

// ================= KONEKSI ULANG MQTT =================
void reconnectMQTT() {
  static unsigned long lastCoba = 0;

  if (client.connected()) return;
  if (millis() - lastCoba < 5000) return;

  lastCoba = millis();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[MQTT] WiFi STA belum terhubung");
    return;
  }

  String clientId = "ESP32_" + namaMobil + "_" + String(random(0xffff), HEX);

  Serial.print("[MQTT] Menyambung ke broker... ");

  if (client.connect(clientId.c_str())) {
    Serial.println("OK");

    client.subscribe((namaMobil + "/arah").c_str());
    client.subscribe((namaMobil + "/kecepatan").c_str());
    client.subscribe((namaMobil + "/lengan").c_str());
    client.subscribe((namaMobil + "/capit").c_str());
    client.subscribe((namaMobil + "/wifi").c_str());

    client.publish((namaMobil + "/ssid").c_str(), WiFi.SSID().c_str(), true);

    servoLengan.write(15);
    servoCapit.write(15);

    client.publish((namaMobil + "/lengan").c_str(), "15");
    client.publish((namaMobil + "/capit").c_str(), "15");

    kirimLog("MQTT Terhubung (" + namaMobil + ") - Servo 15 deg");
  } else {
    Serial.printf("GAGAL, state=%d\n", client.state());
  }
}

// ================= SINKRONISASI WAKTU NTP WIB =================
bool sinkronisasiWaktuNTP() {
  Serial.println("[WAKTU] Sinkronisasi waktu dari server NTP (WIB)...");

  // WIB = UTC+7
  configTzTime("WIB-7", "pool.ntp.org", "time.google.com");

  struct tm waktuNTP;

  if (!getLocalTime(&waktuNTP, 15000) || (waktuNTP.tm_year + 1900) < 2024) {
    Serial.println("[WAKTU] NTP belum mendapatkan waktu yang valid. Akan mencoba kembali.");
    waktuNTPValid = false;
    return false;
  }

  // Simpan waktu WIB dari NTP ke RTC DS3231
  if (rtcTersedia) {
    rtc.adjust(DateTime(
      waktuNTP.tm_year + 1900,
      waktuNTP.tm_mon + 1,
      waktuNTP.tm_mday,
      waktuNTP.tm_hour,
      waktuNTP.tm_min,
      waktuNTP.tm_sec
    ));

    Serial.println("[WAKTU] RTC DS3231 berhasil diperbarui dari NTP.");
  }

  waktuNTPValid = true;

  Serial.printf("[WAKTU] NTP berhasil: %02d-%02d-%04d %02d:%02d:%02d WIB\n",
                waktuNTP.tm_mday,
                waktuNTP.tm_mon + 1,
                waktuNTP.tm_year + 1900,
                waktuNTP.tm_hour,
                waktuNTP.tm_min,
                waktuNTP.tm_sec);

  return true;
}

// ================= TASK LATAR BELAKANG DI CORE 0 =================
void taskBackground(void *pvParameters) {
  unsigned long lastSuhu = 0;
  unsigned long lastSD = 0;
  unsigned long lastFirebase = 0;

  for (;;) {

    // 1. Baca MLX90614 setiap 1 detik
    if (millis() - lastSuhu >= 1000) {
      lastSuhu = millis();

      if (sensorTersedia) {
        float bacaSuhu = mlx.readObjectTempC();

        if (!isnan(bacaSuhu) && bacaSuhu > -70 && bacaSuhu < 380) {
          suhuTerkini = bacaSuhu;
        }
      }
    }

    // Ambil waktu dari RTC DS3231
    if (rtcTersedia) {
      DateTime now = rtc.now();

      snprintf(jamTerkini, sizeof(jamTerkini), "%02d:%02d:%02d",
               now.hour(), now.minute(), now.second());
    } else {
      // Jika RTC tidak tersedia, gunakan waktu sistem NTP ESP32
      struct tm waktuSistem;

      if (getLocalTime(&waktuSistem, 10)) {
        snprintf(jamTerkini, sizeof(jamTerkini), "%02d:%02d:%02d",
                 waktuSistem.tm_hour,
                 waktuSistem.tm_min,
                 waktuSistem.tm_sec);
      }
    }

    // 2. Simpan rekaman ke SD Card setiap 3 detik
    if (millis() - lastSD >= 3000) {
      lastSD = millis();

      if (sdTersedia) {
        File file = SD.open("/log_robot.csv", FILE_APPEND);

        if (file) {
          file.println(String(jamTerkini) + "," + String(suhuTerkini, 2));
          file.close();
          statusSDTerkini = "Tersimpan";
        } else {
          statusSDTerkini = "Gagal Tulis";
        }
      }
    }

    // 3. Kirim ke Firebase ketika suhu >= 45°C
    if (suhuTerkini >= 45.0 && (millis() - lastFirebase >= 2500)) {
      lastFirebase = millis();

      if (WiFi.status() == WL_CONNECTED) {
        bool berhasil = false;
        firebaseDitolak = false;

        WiFiClientSecure secure;
        secure.setInsecure();
        secure.setTimeout(5);

        HTTPClient http;
        http.setReuse(false);
        http.setConnectTimeout(5000);
        http.setTimeout(5000);

        if (http.begin(secure, firebaseUrl)) {
          http.addHeader("Content-Type", "application/json");

          String jsonPayload = "{\"temperature\":" +
                               String(suhuTerkini, 2) +
                               ",\"hotspot\":true}";

          int httpResponseCode = http.PATCH(jsonPayload);

          if (httpResponseCode > 0 && httpResponseCode < 300) {
            berhasil = true;
          }
          else if (httpResponseCode == 401 || httpResponseCode == 403) {
            firebaseDitolak = true;

            Serial.println("[FIREBASE] ACCESS DENIED - tim belum diaktifkan. Klik 'Jadikan aktif' di dashboard.");
          }
          else {
            Serial.printf("[FIREBASE] Gagal, kode: %d (%s)\n",
                          httpResponseCode,
                          httpResponseCode < 0
                          ? HTTPClient::errorToString(httpResponseCode).c_str()
                          : http.getString().c_str());
          }

          http.end();
        }
        else {
          Serial.println("[FIREBASE] http.begin gagal");
        }

        statusFirebaseOK = berhasil;
        updateStatusFirebase = true;
      }
      else {
        Serial.println("[FIREBASE] WiFi tidak terhubung");
      }
    }

    vTaskDelay(300 / portTICK_PERIOD_MS);
  }
}

// ================= AKTIFKAN AP + PORTAL WIFIMANAGER =================
// AP terbuka (tanpa password), portal berjalan non-blocking
void aktifkanPortal() {
  Serial.println("[AP] Mengaktifkan Access Point + WiFiManager...");

  WiFi.mode(WIFI_AP_STA);
  wm.startConfigPortal(apSSID.c_str());

  Serial.println("[AP] Nama WiFi (tanpa password): " + apSSID);
  Serial.println("[AP] Buka portal di: http://" + WiFi.softAPIP().toString());
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);

  pinMode(PIN_BOOT, INPUT_PULLUP);

  // Pasang timer khusus servo
  ESP32PWM::allocateTimer(2);
  ESP32PWM::allocateTimer(3);

  servoLengan.setPeriodHertz(50);
  servoCapit.setPeriodHertz(50);

  servoLengan.attach(PIN_SERVO_LENGAN, 500, 2400);
  servoCapit.attach(PIN_SERVO_CAPIT, 500, 2400);

  servoLengan.write(15);
  servoCapit.write(165);

  Wire.begin(21, 22);

  // Setup Pin Motor
  pinMode(ENA, OUTPUT);
  pinMode(IN1, OUTPUT);
  pinMode(IN2, OUTPUT);

  pinMode(ENB, OUTPUT);
  pinMode(IN3, OUTPUT);
  pinMode(IN4, OUTPUT);

  berhenti();

  // Setup Sensor Suhu MLX90614
  if (mlx.begin()) {
    sensorTersedia = true;
    Serial.println("Sensor MLX90614 berhasil terdeteksi.");
  }
  else {
    sensorTersedia = false;
    Serial.println("[PERINGATAN] Sensor MLX90614 tidak terdeteksi!");
  }

  // Setup RTC DS3231
  if (rtc.begin()) {
    rtcTersedia = true;
    Serial.println("RTC DS3231 berhasil terdeteksi.");

    if (rtc.lostPower()) {
      Serial.println("[INFO] RTC kehilangan daya. Waktu sementara memakai waktu compile dan akan diperbarui dari NTP setelah WiFi terhubung.");
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
  } else {
    rtcTersedia = false;
    Serial.println("[PERINGATAN] RTC DS3231 tidak terdeteksi di SDA(21)/SCL(22)! Waktu memakai NTP ESP32 jika tersedia.");
  }

  // Setup SD Card
  if (SD.begin(SD_CS)) {
    sdTersedia = true;
    Serial.println("SD Card siap.");
  }
  else {
    sdTersedia = false;
    Serial.println("SD Card gagal / tidak terpasang.");
  }

  // Koneksi WiFi
  WiFi.mode(WIFI_STA);

  if (digitalRead(PIN_BOOT) == LOW) {
    Serial.println("[NOTIF] Tombol BOOT ditekan -> Mereset WiFi...");
    wm.resetSettings();
  }

  WiFi.begin();

  Serial.print("Menyambung ke WiFi tersimpan (maks 5 detik)");

  unsigned long mulaiKoneksi = millis();

  while (WiFi.status() != WL_CONNECTED &&
         (millis() - mulaiKoneksi < 5000)) {
    delay(250);
    Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi Terhubung! IP: " + WiFi.localIP().toString());

    // Sinkronkan jam ESP32 dari NTP, lalu perbarui RTC DS3231
    waktuNTPValid = sinkronisasiWaktuNTP();
  } else {
    Serial.println("\n[NOTIF] WiFi belum tersambung. Atur lewat portal: " + apSSID);
  }

  lastCobaNTP = millis();

  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);

  // Portal WiFiManager selalu aktif
  wm.setConfigPortalBlocking(false);
  wm.setConfigPortalTimeout(0);
  wm.setSaveConnectTimeout(15);
  aktifkanPortal();

  // Setup MQTT
  espClient.setNoDelay(true);
  client.setServer(mqtt_server, 1883);
  client.setCallback(callback);

  // Jalankan Task Sensor, SD Card & Firebase di Core 0
  xTaskCreatePinnedToCore(
    taskBackground,
    "TaskBackground",
    16384,
    NULL,
    1,
    NULL,
    0
  );
}

// ================= LOOP UTAMA DI CORE 1 =================
void loop() {
  // Layani halaman WiFiManager
  wm.process();

  if (!client.connected()) {
    reconnectMQTT();
  }

  client.loop();

  unsigned long sekarang = millis();

  // Jika NTP belum berhasil, coba lagi setiap 30 detik
  if (WiFi.status() == WL_CONNECTED && !waktuNTPValid &&
      (sekarang - lastCobaNTP >= 30000)) {
    lastCobaNTP = sekarang;

    Serial.println("[WAKTU] Mencoba sinkronisasi NTP ulang...");
    waktuNTPValid = sinkronisasiWaktuNTP();
  }

  // Pastikan AP & portal tidak hilang (WiFiManager menutupnya setelah tersambung)
  static unsigned long lastCekAP = 0;

  if (sekarang - lastCekAP >= 3000) {
    lastCekAP = sekarang;

    if (wm.getConfigPortalActive() && WiFi.getMode() != WIFI_AP_STA) {
      wm.stopConfigPortal();
    }

    if (!wm.getConfigPortalActive()) {
      aktifkanPortal();
    }
  }

  // Laporkan status pengiriman suhu ke dashboard MQTT
  if (updateStatusFirebase) {
    updateStatusFirebase = false;

    if (client.connected()) {
      client.publish(
        (namaMobil + "/firebase").c_str(),
        statusFirebaseOK
          ? "Terkirim (>=45C)"
          : (firebaseDitolak
             ? "Access Denied (tim belum aktif)"
             : "Gagal")
      );
    }
  }

  // Kirim Telemetri MQTT setiap 1 detik
  if (sekarang - lastTimerTelemetri >= 1000) {
    lastTimerTelemetri = sekarang;

    if (client.connected()) {
      client.publish(
        (namaMobil + "/suhu").c_str(),
        String(suhuTerkini, 2).c_str()
      );

      client.publish(
        (namaMobil + "/waktu").c_str(),
        jamTerkini
      );

      client.publish(
        (namaMobil + "/sd").c_str(),
        statusSDTerkini.c_str()
      );
    }
  }
}