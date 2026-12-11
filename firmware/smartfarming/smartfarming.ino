#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <SPI.h>
#include <LoRa.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASS, MQTT_USER, MQTT_PASS

// ---------- Pin LoRa (default VSPI ESP32) ----------
#define LORA_SCK   5
#define LORA_MISO  19
#define LORA_MOSI  18
#define LORA_SS    27
#define LORA_RST   14
#define LORA_DIO0  26

// ---------- Setting LoRa (HARUS sama dengan transmitter) ----------
#define LORA_FREQ       433E6
#define LORA_SYNC_WORD  0xA5

// ---------- Broker EMQX ----------
const char* CLIENT_ID = "esp32-gateway-01";   // harus unik di broker
const char* MQTT_HOST = "g8df1161.ala.asia-southeast1.emqxsl.com";
const int   MQTT_PORT = 8883;

// ---------- Sertifikat CA EMQX ----------
const char* CA_CERT = R"EOF(
-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)EOF";

WiFiClientSecure net;
PubSubClient mqtt(net);

// ---------- Antrian kecil: menyimpan data bila MQTT/WiFi sedang putus ----------
struct Reading {
  char  id[32];
  float temperature;
  float humidity;
};
const int QUEUE_SIZE = 10;
Reading queueBuf[QUEUE_SIZE];
int qHead = 0, qCount = 0;

void enqueue(const char* id, float t, float h) {
  if (qCount == QUEUE_SIZE) {            // penuh: buang yang paling lama
    qHead = (qHead + 1) % QUEUE_SIZE;
    qCount--;
  }
  int tail = (qHead + qCount) % QUEUE_SIZE;
  strncpy(queueBuf[tail].id, id, sizeof(queueBuf[tail].id) - 1);
  queueBuf[tail].id[sizeof(queueBuf[tail].id) - 1] = '\0';
  queueBuf[tail].temperature = t;
  queueBuf[tail].humidity = h;
  qCount++;
}

// Kirim isi antrian ke MQTT selama koneksi ada
void flushQueue() {
  while (qCount > 0 && mqtt.connected()) {
    Reading& r = queueBuf[qHead];

    char topic[64];
    snprintf(topic, sizeof(topic), "kandang/%s/data", r.id);

    char payload[64];
    snprintf(payload, sizeof(payload),
             "{\"temperature\":%.1f,\"humidity\":%.1f}",
             r.temperature, r.humidity);

    bool ok = mqtt.publish(topic, payload);
    Serial.printf("MQTT publish %s -> %s : %s\n", ok ? "OK" : "GAGAL", topic, payload);
    if (!ok) break;                      // coba lagi di putaran berikutnya

    qHead = (qHead + 1) % QUEUE_SIZE;
    qCount--;
  }
}

// ---------- LoRa ----------
bool initLoRa() {
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_SS);
  LoRa.setPins(LORA_SS, LORA_RST, LORA_DIO0);
  if (!LoRa.begin(LORA_FREQ)) return false;
  LoRa.setSyncWord(LORA_SYNC_WORD);
  LoRa.setSpreadingFactor(9);
  LoRa.setSignalBandwidth(125E3);
  LoRa.setCodingRate4(5);
  LoRa.enableCrc();
  return true;
}

void handleLoRa() {
  int size = LoRa.parsePacket();
  if (size == 0) return;

  char buf[128];
  int n = 0;
  while (LoRa.available() && n < (int)sizeof(buf) - 1) buf[n++] = (char)LoRa.read();
  buf[n] = '\0';
  while (LoRa.available()) LoRa.read();  // buang sisa bila terlalu panjang

  Serial.printf("LoRa terima (RSSI %d, SNR %.1f): %s\n",
                LoRa.packetRssi(), LoRa.packetSnr(), buf);

  char id[32];
  float t, h;
  if (sscanf(buf, "{\"id\":\"%31[A-Za-z0-9_-]\",\"temperature\":%f,\"humidity\":%f}",
             id, &t, &h) != 3) {
    Serial.println("Format paket tidak dikenal, dibuang");
    return;
  }
  if (t < -40 || t > 85 || h < 0 || h > 100) {
    Serial.println("Nilai di luar rentang sensor, dibuang");
    return;
  }

  enqueue(id, t, h);
}

// ---------- WiFi / NTP / MQTT ----------
void connectWiFi() {
  Serial.printf("Menyambung WiFi %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (millis() - start > 30000) {
      Serial.println("\nWiFi gagal, restart...");
      ESP.restart();
    }
  }
  Serial.printf("\nWiFi OK, IP: %s\n", WiFi.localIP().toString().c_str());
}

// TLS butuh jam yang benar untuk memeriksa masa berlaku sertifikat
void syncTime() {
  Serial.print("Sinkron waktu NTP");
  configTime(7 * 3600, 0, "pool.ntp.org", "time.google.com");
  time_t now = time(nullptr);
  unsigned long start = millis();
  while (now < 1700000000) {
    delay(500);
    Serial.print(".");
    now = time(nullptr);
    if (millis() - start > 30000) {
      Serial.println("\nNTP gagal, restart...");
      ESP.restart();
    }
  }
  Serial.println(" OK");
}

unsigned long lastWifiTry = 0;
unsigned long wifiDownSince = 0;
unsigned long lastMqttTry = 0;

// Non-blocking supaya paket LoRa tetap terbaca saat WiFi/MQTT bermasalah
void maintainConnections() {
  if (WiFi.status() != WL_CONNECTED) {
    if (wifiDownSince == 0) wifiDownSince = millis();
    if (millis() - wifiDownSince > 10UL * 60UL * 1000UL) {   // putus > 10 menit
      Serial.println("WiFi putus terlalu lama, restart...");
      ESP.restart();
    }
    if (millis() - lastWifiTry > 10000) {
      lastWifiTry = millis();
      Serial.println("WiFi putus, mencoba menyambung ulang...");
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    return;
  }
  wifiDownSince = 0;

  if (!mqtt.connected()) {
    if (lastMqttTry != 0 && millis() - lastMqttTry < 5000) return;
    lastMqttTry = millis();
    Serial.print("Menyambung MQTT...");
    if (mqtt.connect(CLIENT_ID, MQTT_USER, MQTT_PASS)) {
      Serial.println("terhubung");
    } else {
      // rc -2: TLS/TCP gagal (cek CA, jam, host) | rc 5: username/password salah
      Serial.printf("gagal rc=%d\n", mqtt.state());
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  if (initLoRa()) Serial.println("LoRa siap");
  else            Serial.println("LoRa GAGAL, cek wiring/pin");

  connectWiFi();
  syncTime();

  net.setCACert(CA_CERT);
  // Untuk tes sementara bila sertifikat bermasalah, ganti baris di atas dengan:
  // net.setInsecure();

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setKeepAlive(30);
  mqtt.setBufferSize(256);
}

void loop() {
  maintainConnections();
  mqtt.loop();

  handleLoRa();    // baca paket dari kandang
  flushQueue();    // kirim ke EMQX bila koneksi ada
}