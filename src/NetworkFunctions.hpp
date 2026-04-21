#ifndef NETWORK_FUNCTIONS_HPP
#define NETWORK_FUNCTIONS_HPP
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <SD.h>
#include <vector>
#include <DNSServer.h>
#include "config.hpp"
#include <Ethernet.h>
#include "certs.h"
#include "MbedTLSHandler.hpp"
bool httpRequestInProgress = false;
unsigned long httpRequestStartTime = 0;
const unsigned long HTTP_REQUEST_TIMEOUT = 6000;
unsigned long sdSaveTime = 0;

static String _stripScheme(const String &url)
{
  int i = url.indexOf("://");
  return (i != -1) ? url.substring(i + 3) : url;
}
String getDomainFromUrl(const String &url)
{
  String s = _stripScheme(url);
  int slash = s.indexOf("/");
  return (slash != -1) ? s.substring(0, slash) : s;
}
String getPathFromUrl(const String &url)
{
  String s = _stripScheme(url);
  int slash = s.indexOf("/");
  return (slash != -1) ? s.substring(slash) : "/";
}

class MyEthernetServer : public EthernetServer
{
public:
  MyEthernetServer(uint16_t port) : EthernetServer(port) {}
  void begin(uint16_t port = 0) override
  {
    EthernetServer::begin();
  }
};

// Forward declarations
extern PubSubClient mqtt;
extern WiFiClient esp32;
// EthernetServer ethServer(80);
MyEthernetServer ethServer(80);
extern DNSServer dnsServer;
extern const byte DNS_PORT;
extern bool dnsStarted;
extern unsigned long checkTime;
extern unsigned long sendTime;
extern bool flagGetJobNum;
extern String jobNum;
extern ErrorBlinker errorBlinker;
extern ErrorMessages errorMessages;
extern String getTimeNow();
extern String getTimeDateNow();
extern bool sdReady;
bool wifiConnected = false;
bool wifiConnecting = false;
bool apReady = false;
unsigned long wifiConnectStartTime = 0;
const unsigned long WIFI_CONNECT_TIMEOUT = 10000; // 10 detik timeout (sebelumnya 30000)
bool staConnectionAttemptFailed = false;          // Flag untuk berhenti mencoba koneksi STA

// Function declarations
IpAddressSplit parsingIP(String data);
void mqttCallback(char *topic, byte *payload, unsigned int length);
void checkWiFi(int timeout);
void get_JobNum();
void startDNSServer();
void stopDNSServer();
void configNetwork();
void configProtocol();
void sendDataMQTT(String dataSend, String publishTopic, int intervalSend);
void sendDataHTTP(String data, String serverPath, String httpUsername, String httpPassword, int intervalSend);
void saveToSD(String data);
void sendBackupData();
static void flushRamBackup(); // forward declaration
void printSDFileToSerial();   // Added forward declaration
void clearAllSDData();
void printRamBackupToSerial(); // Deklarasi fungsi cetak data RAM

// Move RAM Backup structures to global scope
struct RamBackupEntry
{
  String payload;
};
static std::vector<RamBackupEntry> ramBackupQueue;

static int getRamBackupMax()
{
  size_t freeHeap = ESP.getFreeHeap();
  if (freeHeap < 60000)
    return 30;
  int calculatedMax = (int)((freeHeap - 50000) / 256);
  // Batasi secara paksa agar maksimal hanya 50 entri (sekitar 12.5 KB)
  return (calculatedMax > 50) ? 50 : calculatedMax;
}

// Implementation
IpAddressSplit parsingIP(String data)
{
  IpAddressSplit result;
  int start = 0, j = 0;
  int len = data.length();
  for (int i = 0; i <= len; i++)
  {
    if (i == len || data.charAt(i) == '.' || data.charAt(i) == ',')
    {
      if (j < 5)
      {
        result.ip[j] = data.substring(start, i).toInt();
        j++;
      }
      start = i + 1;
    }
  }
  return result;
}

void mqttCallback(char *topic, byte *payload, unsigned int length)
{
  String command(reinterpret_cast<const char *>(payload), length);
  StaticJsonDocument<200> commandJson;
  if (deserializeJson(commandJson, command))
    return;

  for (byte i = 1; i < jumlahOutputDigital + 1; i++)
    if (commandJson.containsKey(digitalOutput[i].name))
      digitalWrite(2, commandJson[digitalOutput[i].name].as<bool>());
}

void checkWiFi(int timeout)
{
  if (networkSettings.networkMode == "WiFi" || (networkSettings.networkMode == "Ethernet" && networkSettings.ssid.length() > 1))
  {
    if (networkSettings.macAddress.length() < 10)
      networkSettings.macAddress = WiFi.macAddress();
    if (millis() - checkTime >= timeout)
    {
      wl_status_t status = WiFi.status();
      if (status != WL_CONNECTED && !wifiConnecting)
      {
        if (networkSettings.networkMode == "WiFi")
          errorBlinker.trigger(5, 500);
        SLOGLN("[WiFi Check] Status: " + String(status) + " (Disconnected). Reconnecting...");
        wifiConnecting = true;
        wifiConnectStartTime = millis();
        WiFi.begin(networkSettings.ssid.c_str(), networkSettings.password.c_str());
      }

      if (wifiConnecting && (millis() - wifiConnectStartTime > WIFI_CONNECT_TIMEOUT))
      {
        Serial.println("Warning: WiFi connection timeout.");
        wifiConnecting = false;
        WiFi.disconnect(true);
        delay(500);
        staConnectionAttemptFailed = false;
      }
      if (status == WL_CONNECTED)
      {
        if (!wifiConnected || wifiConnecting)
        {
          SLOG("[WiFi] Connected | IP: %s | RSSI: %d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
          wifiConnected = true;
          wifiConnecting = false;
          staConnectionAttemptFailed = false;
          WiFi.setAutoReconnect(true);

          if (flagGetJobNum && networkSettings.networkMode == "WiFi")
          {
// Ambil JobNum hanya jika WiFi adalah koneksi utama (untuk menghindari bentrok request)
#ifndef DEBUG
            get_JobNum();
#endif
          }
        }
      }
      else
      {
        wifiConnected = false;
      }
      checkTime = millis();
    }
    if (apReady && millis() % 30000 < 100)
    {
      Serial.printf("[AP Status] Clients: %d | IP: %s\n", WiFi.softAPgetStationNum(), WiFi.softAPIP().toString().c_str());
    }
  }
}

void get_JobNum()
{
  bool ethReady = (networkSettings.networkMode == "Ethernet") && (Ethernet.linkStatus() == LinkON);
  bool wifiReady = (WiFi.status() == WL_CONNECTED);
  if (!ethReady && !wifiReady)
    return;

  if (ethReady)
  {
    EthernetClient ethClient;
    ethClient.setTimeout(5000);
    int result = perform_https_request_mbedtls(
        ethClient,
        getDomainFromUrl(networkSettings.erpUrl).c_str(),
        getPathFromUrl(networkSettings.erpUrl).c_str(),
        "", networkSettings.erpUsername.c_str(), networkSettings.erpPassword.c_str());
    if (result == 200)
    {
      flagGetJobNum = 0;
    }
    return;
  }

  WiFiClientSecure client;
  HTTPClient http;
  client.setInsecure();
  http.begin(client, networkSettings.erpUrl.c_str());
  http.setAuthorization(networkSettings.erpUsername.c_str(), networkSettings.erpPassword.c_str());
  http.setTimeout(5000);

  int httpResponseCode = http.GET();

  if (httpResponseCode > 0)
  {
    StaticJsonDocument<512> doc;
    DeserializationError error = deserializeJson(doc, http.getStream());

    if (!error)
    {
      jobNum = doc["value"][0]["LaborDtl_JobNum"].as<String>();
      Serial.println("[ERP] Job Number: " + jobNum);
      flagGetJobNum = 0;
    }
    else
    {
      Serial.printf("[ERP] JSON Parse failed: %s\n", error.c_str());
    }
  }
  else
  {
    Serial.printf("[ERP] Request Failed: %d\n", httpResponseCode);
  }
  http.end();
}

void startDNSServer()
{
  if (!dnsStarted && apReady)
  {
    delay(500);
    dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());
    dnsStarted = true;
    ESP_LOGI("DNS", "DNS started: %s", WiFi.softAPIP().toString().c_str());
  }
}

void stopDNSServer()
{
  if (dnsStarted)
  {
    dnsServer.stop();
    dnsStarted = false;
    ESP_LOGI("DNS", "DNS server stopped");
  }
}

void configNetwork()
{
  if (networkSettings.networkMode == "WiFi")
  {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    delay(500);
    WiFi.mode(WIFI_AP_STA);
    delay(500);
    esp_err_t err = esp_wifi_set_mac(WIFI_IF_STA, mac);
    ESP_LOGI("WiFi", "Init AP+STA | MAC set: %s", err == ESP_OK ? "OK" : "FAIL");
    delay(200);
    WiFi.onEvent([](WiFiEvent_t e, WiFiEventInfo_t i)
                 { wifiConnecting = false; wifiConnected = true; }, ARDUINO_EVENT_WIFI_STA_CONNECTED);
    WiFi.onEvent([](WiFiEvent_t e, WiFiEventInfo_t i)
                 { wifiConnected = false; }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.onEvent([](WiFiEvent_t e, WiFiEventInfo_t i)
                 { ESP_LOGI("WiFi", "IP:%s", WiFi.localIP().toString().c_str()); }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
    WiFi.softAPConfig(IPAddress(10, 22, 7, 3), IPAddress(10, 22, 7, 1), IPAddress(255, 255, 255, 0)); // Set custom AP IP
    static const uint8_t AP_CHANNEL = 6;
    bool apStarted = WiFi.softAP(
        networkSettings.apSsid.c_str(),     // SSID
        networkSettings.apPassword.c_str(), // Password
        AP_CHANNEL,                         // Channel (fixed ke 6)
        0,                                  // SSID Hidden (0=visible, 1=hidden)
        4                                   // Max connections
    );
    if (apStarted)
    {
      unsigned long apWait = millis();
      while (millis() - apWait < 1000)
      {
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      if (WiFi.softAPIP() == IPAddress(0, 0, 0, 0))
      {
        Serial.println("  ✗ AP Failed - IP is 0.0.0.0");
        Serial.println("  → Retrying AP start...");
        WiFi.softAPdisconnect(true);
        delay(500);
        apStarted = WiFi.softAP(networkSettings.apSsid.c_str(),
                                networkSettings.apPassword.c_str(), AP_CHANNEL, 0, 4);
        delay(1000);
      }
      if (WiFi.softAPIP() != IPAddress(0, 0, 0, 0))
      {
        apReady = true;
        Serial.println("  ✓ AP Started Successfully!");
        Serial.printf("    AP IP: %s\n", WiFi.softAPIP().toString().c_str());
        Serial.printf("    AP MAC: %s\n", WiFi.softAPmacAddress().c_str());
        startDNSServer();
      }
      else
      {
        Serial.println("  ✗ AP Failed to start properly");
        apReady = false;
      }
    }
    else
    {
      Serial.println("  ✗ Failed to start AP");
      apReady = false;
    }
    // STEP 6: Configure Station (STA) IP Settings
    Serial.println("[6/7] Configuring STA IP settings...");
    if (networkSettings.dhcpMode == "DHCP")
    {
      Serial.println("  Using DHCP");
      WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
    }
    else
    {
      Serial.println("  Using Static IP");
      IpAddressSplit hasilParsing;
      hasilParsing = parsingIP(networkSettings.ipAddress);
      IPAddress localIP(hasilParsing.ip[0], hasilParsing.ip[1], hasilParsing.ip[2], hasilParsing.ip[3]);
      hasilParsing = parsingIP(networkSettings.subnetMask);
      IPAddress subnetIP(hasilParsing.ip[0], hasilParsing.ip[1], hasilParsing.ip[2], hasilParsing.ip[3]);
      hasilParsing = parsingIP(networkSettings.ipGateway);
      IPAddress gatewayIP(hasilParsing.ip[0], hasilParsing.ip[1], hasilParsing.ip[2], hasilParsing.ip[3]);
      hasilParsing = parsingIP(networkSettings.ipDNS);
      IPAddress dnsIP(hasilParsing.ip[0], hasilParsing.ip[1], hasilParsing.ip[2], hasilParsing.ip[3]);
      if (WiFi.config(localIP, gatewayIP, subnetIP, dnsIP))
      {
        Serial.println("  ✓ Static IP configured");
        Serial.printf("    IP: %s\n", localIP.toString().c_str());
        Serial.printf("    Gateway: %s\n", gatewayIP.toString().c_str());
      }
      else
      {
        Serial.println("  ✗ Failed to configure static IP");
      }
    }

    // =====================================================================
    // STEP 7: Connect to WiFi Network (STA)
    // =====================================================================
    Serial.println("[7/7] Connecting to WiFi network...");
    Serial.printf("  Target SSID: %s\n", networkSettings.ssid.c_str());
    mqtt = PubSubClient(esp32);
    checkTime = millis();
    WiFi.setAutoReconnect(true);
    WiFi.persistent(false);

    wifiConnecting = true;
    wifiConnectStartTime = millis();
    WiFi.begin(networkSettings.ssid.c_str(), networkSettings.password.c_str());

    networkSettings.macAddress = WiFi.macAddress();
    Serial.printf("[WiFi] AP:%s(%s) ready=%d | STA->%s connecting\n",
                  networkSettings.apSsid.c_str(), WiFi.softAPIP().toString().c_str(),
                  apReady, networkSettings.ssid.c_str());
  }

  if (networkSettings.networkMode == "Ethernet")
  {
    Serial.println("CONFIGURING ETHERNET (W5500)");

    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    delay(500);
    WiFi.mode(WIFI_AP_STA);
    delay(500);

    Serial.println("[1/5] Starting Access Point...");
    WiFi.softAPConfig(IPAddress(10, 22, 7, 3), IPAddress(10, 22, 7, 1), IPAddress(255, 255, 255, 0));
    static const uint8_t AP_CHANNEL = 6;
    bool apStarted = WiFi.softAP(networkSettings.apSsid.c_str(),
                                 networkSettings.apPassword.c_str(), AP_CHANNEL, 0, 4);
    // blok reset kedua dihapus
    // STA selalu aktif di mode Ethernet, jika ada SSID langsung connect
    esp_wifi_set_mac(WIFI_IF_STA, mac);
    staConnectionAttemptFailed = false;
    wifiConnected = false;
    if (networkSettings.ssid.length() > 1)
    {
      Serial.printf("  ✓ Starting WiFi STA to: %s\n", networkSettings.ssid.c_str());
      WiFi.setAutoReconnect(true);
      WiFi.persistent(false);
      // Konfigurasi IP statis khusus untuk interface WiFi STA
      WiFi.config(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
      WiFi.begin(networkSettings.ssid.c_str(), networkSettings.password.c_str());
      wifiConnecting = true;
      wifiConnectStartTime = millis();
    }
    else
    {
      Serial.println("  ⚠ No SSID configured, WiFi STA idle (AP still active)");
    }
    // =====================================================================
    // STEP 2: Hardware Reset W5500
    // =====================================================================
    // Serial.println("[2/5] Resetting W5500 chip...");
    pinMode(ETH_RST, OUTPUT);
    digitalWrite(ETH_RST, LOW);
    delay(100);
    digitalWrite(ETH_RST, HIGH);
    delay(200);
    // Serial.println("  ✓ W5500 reset complete");

    Serial.printf("  ✓ SPI initialized (CLK:%d, MISO:%d, MOSI:%d, CS:%d)\n",
                  ETH_CLK, ETH_MISO, ETH_MOSI, ETH_CS);
    Serial.println("[4/5] Initializing Ethernet...");
    Ethernet.init(ETH_CS);
    // ip static
    // IPAddress localIP(10, 22, 7, 3);      // IP Requested
    // IPAddress gatewayIP(10, 22, 7, 1);    // Asumsi Gateway default
    // IPAddress subnetIP(255, 255, 255, 0); // Subnet standard
    // IPAddress dnsIP(8, 8, 8, 8);          // DNS Google

    // // Update variable global agar tampilan di web/serial benar
    // networkSettings.ipAddress = localIP.toString();
    // networkSettings.ipGateway = gatewayIP.toString();
    // networkSettings.subnetMask = subnetIP.toString();
    // networkSettings.ipDNS = dnsIP.toString();
    // networkSettings.dhcpMode = "Static (Forced)";

    // Serial.println("  [FORCE] Starting Ethernet with Static IP: 10.22.7.3 ...");

    // // Syntax: begin(mac, ip, dns, gateway, subnet)
    // Ethernet.begin(mac, localIP, dnsIP, gatewayIP, subnetIP);
    // delay(1000); // Beri waktu untuk inisialisasi PHY

    // Serial.println("  ✓ Ethernet configured manually");
    // ini dhcp
    // Parse IP addresses
    IpAddressSplit hasilParsing;
    hasilParsing = parsingIP(networkSettings.ipAddress);
    IPAddress localIP(hasilParsing.ip[0], hasilParsing.ip[1],
                      hasilParsing.ip[2], hasilParsing.ip[3]);

    hasilParsing = parsingIP(networkSettings.subnetMask);
    IPAddress subnetIP(hasilParsing.ip[0], hasilParsing.ip[1],
                       hasilParsing.ip[2], hasilParsing.ip[3]);

    hasilParsing = parsingIP(networkSettings.ipGateway);
    IPAddress gatewayIP(hasilParsing.ip[0], hasilParsing.ip[1],
                        hasilParsing.ip[2], hasilParsing.ip[3]);

    hasilParsing = parsingIP(networkSettings.ipDNS);
    IPAddress dnsIP(hasilParsing.ip[0], hasilParsing.ip[1],
                    hasilParsing.ip[2], hasilParsing.ip[3]);

    if (networkSettings.dhcpMode == "DHCP")
    {
      Serial.println("  Starting Ethernet with DHCP...");
      if (Ethernet.begin(mac, 10000, 4000) == 0)
      {
        ESP_LOGE("Ethernet", "  ✗ Failed to configure Ethernet using DHCP");
        errorMessages.addMessage(getTimeNow() + " - Failed to start Ethernet (DHCP)");
      }
      else
      {
        Serial.println("  ✓ Ethernet started with DHCP");
        Serial.printf("    IP: %s\n", Ethernet.localIP().toString().c_str());
      }
    }
    else
    {
      Serial.println("  Starting Ethernet with Static IP...");
      Ethernet.begin(mac, localIP, dnsIP, gatewayIP, subnetIP);
      delay(1000);
      Serial.println("  ✓ Ethernet configured with static IP");
    }
    // */ //batas dhcp dikomen saja ini
    // =====================================================================
    // STEP 5: Verify Ethernet Hardware & Link Status
    // =====================================================================
    Serial.println("[5/5] Verifying Ethernet connection...");

    if (Ethernet.hardwareStatus() == EthernetNoHardware)
    {
      ESP_LOGE("Ethernet", "  ✗ W5500 chip not found!");
      errorMessages.addMessage(getTimeNow() + " - W5500 hardware not found");
      errorBlinker.trigger(5, 200);
    }
    else
    {
      Serial.println("  ✓ W5500 chip detected");

      if (Ethernet.linkStatus() == LinkOFF)
      {
        ESP_LOGW("Ethernet", "  ⚠ Ethernet cable not connected");
        errorMessages.addMessage(getTimeNow() + " - Ethernet cable disconnected");
      }
      else if (Ethernet.linkStatus() == LinkON)
      {
        Serial.println("  ✓ Ethernet cable connected");
      }
    }

    // Set MAC Address string
    char macStr[18];
    sprintf(macStr, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    networkSettings.macAddress = macStr;
    ethServer.begin();
    Serial.printf("[ETH] Done | MAC:%s IP:%s Link:%s\n  ETH:http://%s AP:http://%s\n",
                  networkSettings.macAddress.c_str(), Ethernet.localIP().toString().c_str(),
                  Ethernet.linkStatus() == LinkON ? "UP" : "DOWN",
                  Ethernet.localIP().toString().c_str(), WiFi.softAPIP().toString().c_str());
  }
}

void configProtocol()
{
  if (networkSettings.protocolMode == "MQTT")
  {
    mqtt.setServer(networkSettings.endpoint.c_str(), networkSettings.port);
    mqtt.setCallback(mqttCallback);
  }
}

void sendDataMQTT(String dataSend, String publishTopic, int intervalSend)
{
  if (millis() - sendTime >= (intervalSend * 1000))
  {
    bool canSendMqtt = (networkSettings.networkMode == "Ethernet")
                           ? (Ethernet.linkStatus() == LinkON || WiFi.status() == WL_CONNECTED)
                           : (WiFi.status() == WL_CONNECTED);
    if (!canSendMqtt)
    {
      sendTime = millis();
      return;
    }
    if (mqtt.publish(publishTopic.c_str(), dataSend.c_str()))
    {
      if (networkSettings.connStatus == "Not Connected")
      {
        networkSettings.connStatus = "Reconnected";
        sendBackupData();
      }
      else
        networkSettings.connStatus = "Connected";
    }
    sendTime = millis();
  }
}

void sendDataHTTP(String data, String serverPath, String httpUsername, String httpPassword, int intervalSend)
{
  if (intervalSend > 0 && millis() - sendTime < (unsigned long)(intervalSend * 1000))
    return;

  if (httpRequestInProgress)
  {
    if (millis() - httpRequestStartTime > HTTP_REQUEST_TIMEOUT)
    {
      Serial.println("[HTTP] Request timeout - resetting flag");
      httpRequestInProgress = false;
    }
    else
    {
      return;
    }
  }

  httpRequestInProgress = true;
  httpRequestStartTime = millis();
  bool success = false;
  bool isEthReady = (networkSettings.networkMode == "Ethernet") && (Ethernet.linkStatus() == LinkON);
  bool isWifiReady = (WiFi.status() == WL_CONNECTED);

  // Fast-fail: Bypass HTTP timeout and save directly to SD if the Ping checker knows the server is down
  if (!isEthReady && !isWifiReady)
  {
    Serial.println("[HTTP] No Network. Saving directly to SD Card...");
    saveToSD(data);
    httpRequestInProgress = false;
    sendTime = millis();
    return;
  }

  // 1. Eksekusi Berdasarkan Mode
  // Jeda agar SD card selesai operasi sebelum SPI dipakai HTTP
  if (sdReady)
  {
    digitalWrite(SD_CS_PIN, HIGH); // deselect SD
    vTaskDelay(pdMS_TO_TICKS(50)); // jeda 50ms
  }

  // 1. Eksekusi Berdasarkan Mode
  if (isEthReady)
  {
    EthernetClient ethClient;
    ethClient.setTimeout(HTTP_REQUEST_TIMEOUT);
    if (xSemaphoreTake(tlsMutex, pdMS_TO_TICKS(8000)) != pdTRUE)
    {
      saveToSD(data);
      httpRequestInProgress = false;
      sendTime = millis();
      return;
    }
    int result = perform_https_request_mbedtls(
        ethClient,
        getDomainFromUrl(serverPath).c_str(),
        getPathFromUrl(serverPath).c_str(),
        data.c_str(),
        httpUsername.c_str(),
        httpPassword.c_str());

    if (result == 200 || result == 0)
    {
      success = true;
      SLOG("[HTTP] ETH Success (%lums)\n", millis() - httpRequestStartTime);
    }
    else
    {
      Serial.printf("[HTTP] ETH Failed (Code: %d)\n", result);
    }
    xSemaphoreGive(tlsMutex);
  }
  else if (isWifiReady)
  {
    WiFiClientSecure client;
    HTTPClient https;
    client.setInsecure();

    if (https.begin(client, serverPath))
    {
      https.setAuthorization(httpUsername.c_str(), httpPassword.c_str());
      https.addHeader("Content-Type", "application/json");
      https.setTimeout(HTTP_REQUEST_TIMEOUT);
      int httpResponseCode = https.POST(data);
      if (httpResponseCode == 200 || httpResponseCode == 201)
      {
        success = true;
        Serial.printf("[HTTP] WiFi Success (%lums)\n", millis() - httpRequestStartTime);
      }
      else
      {
        Serial.printf("[HTTP] WiFi Failed: %s\n", https.errorToString(httpResponseCode).c_str());
      }
      https.end();
    }
  }
  else
  {
    Serial.println("[HTTP] No Active Connection");
  }
  // 2. Handle Hasil (Update Status & SD Card)
  if (success)
  {
    // Lock mutex sebelum menampung data ke RAM
    if (xSemaphoreTake(ramBackupMutex, portMAX_DELAY) == pdTRUE)
    {
      int maxRam = getRamBackupMax();
      String arrayPayload = data.startsWith("{") ? "[" + data + "]" : data;
      if (arrayPayload.length() > 10)
      {
        if ((int)ramBackupQueue.size() >= maxRam && !ramBackupQueue.empty())
        {
          ramBackupQueue.clear();
          ramBackupQueue.shrink_to_fit(); // Bersihkan antrean dan bebaskan kapasitas memori kembali ke sistem
        }
        ramBackupQueue.push_back({arrayPayload});
      }
      Serial.printf("[Realtime->RAM] Buffered (%d/%d)\n", (int)ramBackupQueue.size(), maxRam);
      xSemaphoreGive(ramBackupMutex);
    }

    if (networkSettings.connStatus == "Not Connected")
    {
      networkSettings.connStatus = "Reconnected";
      Serial.println("[HTTP] Connection restored. Flushing backup data...");
      flushRamBackup();
      printSDFileToSerial();
      sendBackupData();
    }
    else
    {
      networkSettings.connStatus = "Connected";
      // Kirim RAM backup langsung ke BACKUP_ENDPOINT setelah setiap realtime berhasil
      flushRamBackup();
    }
  }
  else
  {
    networkSettings.connStatus = "Not Connected";
    saveToSD(data); // simpan ke backup pool saat HTTP gagal
  }
  httpRequestInProgress = false;
  sendTime = millis();
  vTaskDelay(pdMS_TO_TICKS(1));
}

// struct RamBackupEntry
// {
//   String payload;
// };
// static std::vector<RamBackupEntry> ramBackupQueue;

// static int getRamBackupMax()
// {
//   size_t freeHeap = ESP.getFreeHeap();
//   if (freeHeap < 60000)
//     return 30;
//   return (int)((freeHeap - 50000) / 256);
// }

void saveToSD(String data)
{
  Serial.println("Saving to SD card...");
  int maxRam = getRamBackupMax();

  // Lock mutex sebelum RAM fallback
  if (xSemaphoreTake(ramBackupMutex, portMAX_DELAY) == pdTRUE)
  {
    if (data.length() > 10)
    {
      if ((int)ramBackupQueue.size() >= maxRam && !ramBackupQueue.empty())
      {
        ramBackupQueue.clear();
        ramBackupQueue.shrink_to_fit(); // Bersihkan antrean dan bebaskan kapasitas memori kembali ke sistem
      }
      ramBackupQueue.push_back({data.startsWith("{") ? "[" + data + "]" : data});
      Serial.printf("[saveToSD] Buffered to RAM (%d/%d)\n", (int)ramBackupQueue.size(), maxRam);
    }
    xSemaphoreGive(ramBackupMutex);
  }

  if (!sdReady)
  {
    Serial.println("❌ saveToSD: SD not ready");
    return;
  }

  digitalWrite(ETH_CS, HIGH);
  delay(5);

  String dateNow = getTimeDateNow();
  String aiFile = "/analog_monitor.json";
  String diFile = "/digital_monitor.json";
  String mbFile = "/modbus_monitor.json";

  // Helper: append satu JSON object per baris ke file (JSON Lines format)
  auto appendJsonLine = [](const char *path, const String &line)
  {
    File f = SD.open(path, FILE_APPEND);
    if (f)
    {
      f.println(line);
      f.close();
      return true;
    }
    return false;
  };

  // --- Analog Input ---
  {
    extern DynamicJsonDocument jsonSend;
    bool aiOk = true;
    for (byte i = 1; i <= jumlahInputAnalog; i++)
    {
      if (analogInput[i].name == "")
        continue;
      StaticJsonDocument<256> obj;
      obj["kodeSensor"] = analogInput[i].name;
      obj["value"] = analogInput[i].mapValue;
      obj["stringWaktu"] = dateNow;
      obj["additional"]["jobNum"] = (jobNum.length() > 0) ? jobNum : "";
      String line;
      serializeJson(obj, line);
      if (!appendJsonLine(aiFile.c_str(), line))
      {
        aiOk = false;
        break;
      }
    }
    if (!aiOk)
    {
      errorBlinker.trigger(3, 200);
      errorMessages.addMessage(dateNow + " - Failed to open analog_monitor.json");
    }
  }

  // --- Digital Input ---
  {
    bool diOk = true;
    for (byte i = 1; i <= jumlahInputDigital; i++)
    {
      if (digitalInput[i].name == "")
        continue;
      StaticJsonDocument<256> obj;
      obj["kodeSensor"] = digitalInput[i].name;
      obj["value"] = digitalInput[i].value;
      obj["stringWaktu"] = dateNow;
      obj["additional"]["jobNum"] = (jobNum.length() > 0) ? jobNum : "";
      String line;
      serializeJson(obj, line);
      if (!appendJsonLine(diFile.c_str(), line))
      {
        diOk = false;
        break;
      }
    }
    if (!diOk)
    {
      errorBlinker.trigger(3, 200);
      errorMessages.addMessage(dateNow + " - Failed to open digital_monitor.json");
    }
  }

  // --- Modbus Data ---
  {
    extern DynamicJsonDocument jsonSend;
    extern DynamicJsonDocument jsonParam;
    bool mbOk = true;
    if (jsonParam.containsKey("nameData"))
    {
      JsonArray nameData = jsonParam["nameData"];
      for (JsonVariant v : nameData)
      {
        String name = v.as<String>();
        if (!jsonSend.containsKey(name))
          continue;
        StaticJsonDocument<256> obj;
        obj["kodeSensor"] = name;
        obj["value"] = jsonSend[name].as<String>().toFloat();
        obj["stringWaktu"] = dateNow;
        obj["additional"]["jobNum"] = (jobNum.length() > 0) ? jobNum : "";
        String line;
        serializeJson(obj, line);
        if (!appendJsonLine(mbFile.c_str(), line))
        {
          mbOk = false;
          break;
        }
      }
    }
    if (!mbOk)
      errorMessages.addMessage(dateNow + " - Failed to open modbus_monitor.json");
  }

  digitalWrite(SD_CS_PIN, HIGH);
  SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
  SPI.transfer(0xFF); // Memastikan SD Card melepaskan jalur MISO setelah menyimpan file
  SPI.endTransaction();

  Serial.println("✅ Monitor data saved to SD card!");
  ESP_LOGI("SD Card", "✓ Monitor data saved");
}

// Save raw JSON payload to SD for backup
void saveToSDRaw(const String &data)
{
  if (!sdReady || data.length() < 10)
    return;
  digitalWrite(ETH_CS, HIGH);
  vTaskDelay(pdMS_TO_TICKS(5));
  File f = SD.open("/sensor_data.csv", FILE_APPEND);
  if (f)
  {
    f.println(data);
    f.close();
    Serial.println("✅ Raw data saved to /sensor_data.csv");
  }
  else
  {
    Serial.println("❌ Failed to open /sensor_data.csv");
  }
}

void printSDFileToSerial()
{
  Serial.println("\n--- [SD PRINT] START ---");
  if (!sdReady)
    return void(Serial.println("[SD PRINT] FAIL: SD Not Ready"));

  if (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(2000)))
  {
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(3000)))
    {
      digitalWrite(ETH_CS, HIGH);
      vTaskDelay(pdMS_TO_TICKS(5));
      const char *files[] = {"/analog_monitor.json", "/digital_monitor.json", "/modbus_monitor.json"};
      for (const char *path : files)
      {
        if (!SD.exists(path))
        {
          Serial.printf("[SD PRINT] Not found: %s\n", path);
          continue;
        }
        File f = SD.open(path, FILE_READ);
        if (!f)
          continue;

        Serial.printf("\n===== %s (%u bytes) =====\n", path, (unsigned)f.size());
        uint8_t buffer[128]; // Menggunakan buffer agar akses baca sangat cepat
        while (f.available())
        {
          int bytesRead = f.read(buffer, sizeof(buffer));
          Serial.write(buffer, bytesRead);
        }
        Serial.println();
        f.close();
      }
      xSemaphoreGive(spiMutex);
    }
    else
      Serial.println("[SD PRINT] FAIL: SPI Timeout");
    xSemaphoreGive(sdMutex);
  }
  else
    Serial.println("[SD PRINT] FAIL: SD Mutex Timeout");
  Serial.println("--- [SD PRINT] DONE ---\n");
}

void printRamBackupToSerial()
{
  Serial.println("\n--- [RAM PRINT] START ---");
  if (ramBackupQueue.empty())
  {
    Serial.println("RAM Backup is EMPTY.");
  }
  else
  {
    size_t totalBytes = 0;
    for (size_t i = 0; i < ramBackupQueue.size(); i++)
      totalBytes += ramBackupQueue[i].payload.length() + sizeof(RamBackupEntry); // Calculate total memory allocated
    Serial.printf("Total Entries in RAM: %d\n", (int)ramBackupQueue.size());
    Serial.printf("RAM Usage Status: ~%d bytes used for temporary JSON sensor payloads during connection loss.\n", (int)totalBytes);
    for (size_t i = 0; i < ramBackupQueue.size(); i++)
    {
      Serial.printf("[%d] Payload (%d bytes): %s\n", i + 1, ramBackupQueue[i].payload.length(), ramBackupQueue[i].payload.c_str());
    }
  }
  Serial.println("--- [RAM PRINT] DONE ---\n");
}

void clearAllSDData()
{
  if (!sdReady)
    return;
  digitalWrite(ETH_CS, HIGH);
  vTaskDelay(pdMS_TO_TICKS(5));
  const char *files[] = {// Restrict deletion target to monitor files
                         "/analog_monitor.csv",
                         "/digital_monitor.csv",
                         "/modbus_monitor.csv"};
  for (const char *f : files)
  {
    if (SD.exists(f))
    {
      SD.remove(f);
      Serial.printf("[SD] Deleted: %s\n", f);
    }
  }
}

static const char *REALTIME_ENDPOINT = "https://api-logger-dev2.medionindonesia.com/api/v1/UpdateLoggingRealtime";
static const char *BACKUP_ENDPOINT = "https://api-logger-dev2.medionindonesia.com/api/v1/AddBackupList";
static bool sendBackupChunk(const String &payload, const char *contentType = "application/json")
{
  unsigned long t0 = millis();
  bool ok = false;

  Serial.printf("\n[AddBackupList] >>> Sending payload (%d bytes):\n%s\n", payload.length(), payload.c_str());

  if (networkSettings.networkMode == "Ethernet" && Ethernet.linkStatus() == LinkON)
  {
    EthernetClient ethClient;
    ethClient.setTimeout(5000);
    String serverPath = String(BACKUP_ENDPOINT);
    // Update credentials to ERP and fix HTTP response check
    int result = perform_https_request_mbedtls(ethClient, getDomainFromUrl(serverPath).c_str(), getPathFromUrl(serverPath).c_str(), payload.c_str(), networkSettings.mqttUsername.c_str(), networkSettings.mqttPassword.c_str(), contentType);
    ok = (result == 200);
    Serial.printf("[AddBackupList][ETH] %s | %d bytes | %lums\n", ok ? "✅ OK" : "❌ FAIL", payload.length(), millis() - t0);
  }
  else if (WiFi.status() == WL_CONNECTED)
  {
    WiFiClientSecure client;
    HTTPClient https;
    client.setInsecure();
    if (https.begin(client, BACKUP_ENDPOINT))
    {
      // Update WiFi credentials to ERP
      https.setAuthorization(networkSettings.erpUsername.c_str(), networkSettings.erpPassword.c_str());
      https.addHeader("Content-Type", contentType);
      https.setTimeout(5000);
      int httpCode = https.POST(payload);
      ok = (httpCode == 200 || httpCode == 201);
      Serial.printf("[AddBackupList][WiFi] HTTP %d | %s | %d bytes | %lums\n", httpCode, ok ? "✅ OK" : "❌ FAIL", payload.length(), millis() - t0);
      https.end();
    }
  }
  else
  {
    Serial.println("[AddBackupList] ⚠ SKIP: No network");
  }

  // Simpan ke RAM jika gagal kirim
  if (!ok)
  {
    int maxRam = getRamBackupMax();
    if (xSemaphoreTake(ramBackupMutex, portMAX_DELAY) == pdTRUE)
    {
      if ((int)ramBackupQueue.size() >= maxRam && !ramBackupQueue.empty())
      {
        ramBackupQueue.clear();
        ramBackupQueue.shrink_to_fit(); // Bersihkan antrean dan bebaskan kapasitas memori kembali ke sistem
      }
      ramBackupQueue.push_back({payload});
      Serial.printf("[AddBackupList] Saved to RAM buffer (%d/%d, heap=%u)\n", (int)ramBackupQueue.size(), maxRam, (unsigned)ESP.getFreeHeap());
      xSemaphoreGive(ramBackupMutex);
    }
  }
  return ok;
}

// Kirim semua entry yang tersimpan di RAM buffer ke AddBackupList
static void flushRamBackup()
{
  if (ramBackupQueue.empty())
    return;
  bool isEthReady = (networkSettings.networkMode == "Ethernet") && (Ethernet.linkStatus() == LinkON);
  bool isWifiReady = (WiFi.status() == WL_CONNECTED);
  if (!isEthReady && !isWifiReady)
    return;

  Serial.printf("[RamBackup] Flushing %d entries to AddBackupList... (Free RAM: %u bytes)\n", (int)ramBackupQueue.size(), (unsigned)ESP.getFreeHeap()); // Print remaining RAM
  int sent = 0;
  while (true)
  {
    String currentPayload = "";
    // Lock sebelum membaca index data antrian paling awal
    if (xSemaphoreTake(ramBackupMutex, portMAX_DELAY) == pdTRUE)
    {
      if (!ramBackupQueue.empty())
        currentPayload = ramBackupQueue.front().payload;
      xSemaphoreGive(ramBackupMutex);
    }

    if (currentPayload == "")
      break;

    unsigned long t0 = millis();
    bool ok = false;
    Serial.printf("\n[RamBackup] >>> Payload (%d bytes):\n%s\n", currentPayload.length(), currentPayload.c_str());
    if (isEthReady)
    {
      EthernetClient ethClient;
      ethClient.setTimeout(5000);
      String serverPath = String(BACKUP_ENDPOINT);
      if (xSemaphoreTake(tlsMutex, pdMS_TO_TICKS(8000)) == pdTRUE)
      {
        int result = perform_https_request_mbedtls(ethClient, getDomainFromUrl(serverPath).c_str(), getPathFromUrl(serverPath).c_str(), currentPayload.c_str(), networkSettings.mqttUsername.c_str(), networkSettings.mqttPassword.c_str(), "application/json");
        ok = (result == 200 || result == 201);
        xSemaphoreGive(tlsMutex);
      }
    }
    else if (isWifiReady)
    {
      WiFiClientSecure client;
      HTTPClient https;
      client.setInsecure();
      if (https.begin(client, BACKUP_ENDPOINT))
      {
        https.setAuthorization(networkSettings.erpUsername.c_str(), networkSettings.erpPassword.c_str());
        https.addHeader("Content-Type", "application/json");
        https.setTimeout(5000);
        int httpCode = https.POST(currentPayload);
        ok = (httpCode == 200 || httpCode == 201);
        https.end();
      }
    }
    Serial.printf("[RamBackup] Entry %d -> %s (%lums)\n", sent + 1, ok ? "✅ OK" : "❌ FAIL", millis() - t0);

    if (ok)
    {
      // Lock sebelum menghapus data yang berhasil dikirim
      if (xSemaphoreTake(ramBackupMutex, portMAX_DELAY) == pdTRUE)
      {
        if (!ramBackupQueue.empty())
          ramBackupQueue.erase(ramBackupQueue.begin());
        xSemaphoreGive(ramBackupMutex);
      }
    }
    else
    {
      break;
    }

    sent++;
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  Serial.printf("[RamBackup] Done: %d sent, %d remaining in RAM\n", sent, (int)ramBackupQueue.size());
}

void sendBackupData()
{
  if (sdReady)
  {
    digitalWrite(ETH_CS, HIGH);
    vTaskDelay(pdMS_TO_TICKS(5));
    const char *files[] = {"/analog_monitor.json", "/digital_monitor.json", "/modbus_monitor.json"};
    for (const char *file : files)
    {
      if (!SD.exists(file))
        continue;
      File dataOffline = SD.open(file, FILE_READ);
      if (!dataOffline)
        continue;
      int loaded = 0;
      int maxRam = getRamBackupMax();
      while (dataOffline.available() && (int)ramBackupQueue.size() < maxRam)
      {
        String line = dataOffline.readStringUntil('\n');
        line.trim();
        if (line.length() == 0)
          continue;
        String payload = "[" + line + "]"; // Wrap each line as a JSON array payload
        ramBackupQueue.push_back({payload});
        loaded++;
        esp_task_wdt_reset();
      }
      dataOffline.close();
      Serial.printf("[SD->RAM] Loaded %d entries from %s (heap=%u)\n", loaded, file, (unsigned)ESP.getFreeHeap());
      if (loaded > 0)
        SD.remove(file);
    }
    digitalWrite(SD_CS_PIN, HIGH);
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    SPI.transfer(0xFF); // Kirim 8 dummy clock cycle agar SD Card melepaskan jalur MISO SPI
    SPI.endTransaction();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  flushRamBackup();
}
void sendRawCsvContent(const char *filePath, bool deleteOnSuccess = false)
{
  if (!sdReady || !SD.exists(filePath))
    return;
  digitalWrite(ETH_CS, HIGH);
  vTaskDelay(pdMS_TO_TICKS(5));

  File dataFile = SD.open(filePath, FILE_READ);
  if (!dataFile)
    return;

  DynamicJsonDocument docBatch(4096);
  JsonArray batchArray = docBatch.to<JsonArray>();
  bool isHeader = true;
  bool successAll = true;

  while (dataFile.available())
  {
    String line = dataFile.readStringUntil('\n');
    line.trim();
    if (isHeader)
    {
      isHeader = false;
      continue;
    }
    if (line.length() == 0)
      continue;

    // Parse 5 commas matching "ID,Name,Value,Raw,Type,Date"
    int c1 = line.indexOf(','), c2 = line.indexOf(',', c1 + 1), c3 = line.indexOf(',', c2 + 1), c4 = line.indexOf(',', c3 + 1), c5 = line.indexOf(',', c4 + 1);

    if (c1 > 0 && c5 > c4)
    {
      JsonObject obj = batchArray.createNestedObject();
      obj["kodeSensor"] = line.substring(c1 + 1, c2);
      obj["value"] = line.substring(c2 + 1, c3).toFloat();
      String dateStr = line.substring(c5 + 1);
      dateStr.replace("/", "-");
      obj["stringWaktu"] = dateStr;

      if (jobNum.length() > 0)
        obj.createNestedObject("additional")["jobNum"] = jobNum;

      if (batchArray.size() >= 20 || !dataFile.available())
      {
        String payload;
        serializeJson(docBatch, payload);
        if (!sendBackupChunk(payload, "application/json"))
        {
          successAll = false;
          break;
        }
        docBatch.clear();
        batchArray = docBatch.to<JsonArray>();
      }
    }
  }
  dataFile.close();
  if (successAll && deleteOnSuccess)
    SD.remove(filePath);
}
long measureLatency(String url)
{
  String domain = getDomainFromUrl(url);
  if (domain.length() == 0)
    domain = url;
  int port = (url.indexOf("https://") >= 0) ? 443 : 80;
  unsigned long start = millis();
  bool connected = false;

  if (xSemaphoreTake(tlsMutex, pdMS_TO_TICKS(2500)) == pdTRUE) // Protect Ethernet SPI from cross-core collision
  {
    if (networkSettings.networkMode == "Ethernet")
    {
      EthernetClient client;
      client.setTimeout(2000);
      if (client.connect(domain.c_str(), port))
      {
        connected = true;
        client.stop();
      }
    }
    else
    {
      WiFiClient client;
      client.setTimeout(2000);
      if (client.connect(domain.c_str(), port))
      {
        connected = true;
        client.stop();
      }
    }
    xSemaphoreGive(tlsMutex);
  }

  if (connected)
    return millis() - start;
  return -1;
}

#endif