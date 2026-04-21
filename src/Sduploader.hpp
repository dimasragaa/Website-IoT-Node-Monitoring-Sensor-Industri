#ifndef SD_UPLOADER_HPP
#define SD_UPLOADER_HPP

#include <Arduino.h>
#include <SD.h>
#include <Ethernet.h>
#include "config.hpp"
#include "MbedTLSHandler.hpp"
#include "NetworkFunctions.hpp"

#define SD_UPLOADER_MAX_FILE_SIZE 16384U // 16KB — sesuai heap ~55KB
#define SD_UPLOADER_MAX_RETRY 5
#define SD_UPLOADER_RETRY_DELAY 1000U // ms antar retry
#define SD_UPLOADER_SCAN_DIR "/"      // direktori yang di-scan
#define SD_UPLOADER_TASK_STACK 8192U
#define SD_UPLOADER_TASK_PRIO 1
#define SD_UPLOADER_INTERVAL_MS 30000UL        // scan tiap 30 detik
#define SD_UPLOADER_POST_SEND_PAUSE_MS 60000UL // jeda SD setelah kirim

// ─── Internal helpers ────
extern SemaphoreHandle_t sdMutex;
extern bool sdReady;
static bool _sduploader_sendFileOnce(File &f, size_t fileSize)
{
    bool isEth = (networkSettings.networkMode == "Ethernet") &&
                 (Ethernet.linkStatus() == LinkON);

    f.seek(0); // rewind untuk retry

    if (isEth)
    {
        EthernetClient ethClient;
        ethClient.setTimeout(5000);
        if (xSemaphoreTake(tlsMutex, pdMS_TO_TICKS(10000)) != pdTRUE)
            return false;
        int r = perform_https_request_mbedtls_file(
            ethClient,
            getDomainFromUrl(networkSettings.erpUrl).c_str(),
            getPathFromUrl(networkSettings.erpUrl).c_str(),
            f, fileSize,
            networkSettings.erpUsername.c_str(),
            networkSettings.erpPassword.c_str());
        xSemaphoreGive(tlsMutex);
        return (r == 0 || r == 200);
    }
    else if (WiFi.status() == WL_CONNECTED)
    {
        if (fileSize > 65536U)
            return false;
        f.seek(0);
        String payload;
        payload.reserve(fileSize + 1);
        while (f.available())
        {
            payload += (char)f.read();
            esp_task_wdt_reset();
        }
        WiFiClientSecure client;
        HTTPClient https;
        client.setInsecure();
        if (!https.begin(client, networkSettings.erpUrl.c_str()))
            return false;
        https.setAuthorization(networkSettings.erpUsername.c_str(),
                               networkSettings.erpPassword.c_str());
        https.addHeader("Content-Type", "application/json");
        https.setTimeout(5000);
        int code = https.POST(payload);
        https.end();
        return (code == 200 || code == 201);
    }
    return false;
}

static bool _sduploader_sendFileWithRetry(File &f, size_t fileSize, const char *fileName)
{
    for (int attempt = 1; attempt <= SD_UPLOADER_MAX_RETRY; attempt++)
    {
        esp_task_wdt_reset();
        SLOG("[SDUploader] %s attempt %d/%d\n", fileName, attempt, SD_UPLOADER_MAX_RETRY);
        if (_sduploader_sendFileOnce(f, fileSize))
        {
            SLOG("[SDUploader] %s OK (attempt %d)\n", fileName, attempt);
            return true;
        }
        if (attempt < SD_UPLOADER_MAX_RETRY)
            vTaskDelay(pdMS_TO_TICKS(SD_UPLOADER_RETRY_DELAY));
    }
    SLOG("[SDUploader] %s FAILED after %d retries\n", fileName, SD_UPLOADER_MAX_RETRY);
    return false;
}

// ─── Save send status to CSV ─────────────────────────────────────────────────
static void _sduploader_saveStatusCsv(const char *fileName, size_t fileSize, bool success, int httpCode = 0)
{
    if (!sdReady)
        return;
    File csv = SD.open("/eth_send_log.csv", FILE_APPEND);
    if (!csv)
        return;
    if (csv.size() == 0)
        csv.println("timestamp,filename,size_bytes,status,http_code");
    char line[192];
    snprintf(line, sizeof(line), "%s,%s,%u,%s,%d",
             getTimeDateNow().c_str(),
             fileName,
             (unsigned)fileSize,
             success ? "OK" : "FAIL",
             httpCode);
    csv.println(line);
    csv.close();
}
// ─── Core: scan dir, baca file JSON, kirim, hapus ────────────────────────────
extern SdMonitorCache _sdMonitorCache; // Memastikan cache dikenali

inline bool sdLoadMonitorConfigs(bool forceReload = false)
{
    if (_sdMonitorCache.loaded && !forceReload)
        return true;
    if (!sdReady)
        return false;

    if (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(2000)) != pdTRUE)
        return false;

    // Reset counter setiap kali masuk fungsi baru agar tidak akumulasi lintas-sesi
    _sdMonitorCache.totalLineCount = 0;

    struct
    {
        const char *path;
        String *target;
    } files[] = {
        {"/analog_monitor.json", &_sdMonitorCache.analogJson},
        {"/digital_monitor.json", &_sdMonitorCache.digitalJson},
        {"/modbus_monitor.json", &_sdMonitorCache.modbusJson}};

    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(3000)) == pdTRUE)
    {
        digitalWrite(ETH_CS, HIGH);
        vTaskDelay(pdMS_TO_TICKS(5));

        for (auto &item : files)
        {
            if (SD.exists(item.path))
            {
                File f = SD.open(item.path, FILE_READ);
                if (f)
                {
                    // --- LOGIKA AMBIL 10 DATA TERBARU (Ring Buffer) ---
                    String lines[10];
                    int index = 0;
                    int count = 0;

                    while (f.available())
                    {
                        String line = f.readStringUntil('\n');
                        line.trim();
                        if (line.length() > 0)
                        {
                            lines[index] = line;
                            index = (index + 1) % 10;
                            count++;
                        }
                        esp_task_wdt_reset(); // Cegah watchdog reset saat file panjang
                    }
                    f.close();

                    // Susun kembali max 10 data ke dalam RAM Cache
                    *(item.target) = "";
                    int startIdx = (count > 10) ? index : 0;
                    int totalLines = (count > 10) ? 10 : count;

                    for (int i = 0; i < totalLines; i++)
                    {
                        if (i > 0)
                            *(item.target) += "\n";
                        *(item.target) += lines[(startIdx + i) % 10];
                    }
                    _sdMonitorCache.totalLineCount += totalLines;
                    Serial.printf("[SD Cache] Loaded %d records from %s (total=%d)\n",
                                  totalLines, item.path, _sdMonitorCache.totalLineCount);

                    // Auto-clear jika total data di RAM sudah >= 100
                    if (_sdMonitorCache.totalLineCount >= 100)
                    {
                        _sdMonitorCache.analogJson = "";
                        _sdMonitorCache.digitalJson = "";
                        _sdMonitorCache.modbusJson = "";
                        _sdMonitorCache.totalLineCount = 0;
                        _sdMonitorCache.loaded = false;
                        Serial.println("[SD Cache] CLEARED — limit 100 baris tercapai");
                        xSemaphoreGive(spiMutex);
                        xSemaphoreGive(sdMutex);
                        return false;
                    }
                }
            }
        }
        xSemaphoreGive(spiMutex);
        _sdMonitorCache.loaded = true;
    }
    xSemaphoreGive(sdMutex);
    return true;
}

static void sdUploaderRun()
{
    if (!sdReady)
        return;

    bool isEth = (networkSettings.networkMode == "Ethernet") && (Ethernet.linkStatus() == LinkON);
    bool isWifi = (WiFi.status() == WL_CONNECTED);
    if (!isEth && !isWifi)
    {
        SLOGLN("[SDUploader] No network, skip");
        return;
    }
    if (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(5000)) != pdTRUE)
    {
        SLOGLN("[SDUploader] Cannot acquire sdMutex, skip");
        return;
    }
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(3000)) != pdTRUE)
    {
        xSemaphoreGive(sdMutex);
        return;
    }
    digitalWrite(ETH_CS, HIGH);
    vTaskDelay(pdMS_TO_TICKS(10));

    File root = SD.open(SD_UPLOADER_SCAN_DIR);
    if (!root || !root.isDirectory())
    {
        SLOGLN("[SDUploader] Cannot open root dir");
        return;
    }

    int processed = 0, success = 0;

    while (true)
    {
        File entry = root.openNextFile();
        if (!entry)
            break;
        String name = String(entry.name());
        entry.close();

        if (name.startsWith(".") || name.endsWith("/"))
            continue;
        if (!name.endsWith(".json") || name.indexOf("_monitor.json") >= 0)
            continue;

        String fullPath = String(SD_UPLOADER_SCAN_DIR) + name;
        if (fullPath.charAt(1) == '/')
            fullPath = fullPath.substring(1);

        SLOG("[SDUploader] Found: %s\n", fullPath.c_str());

        File f = SD.open(fullPath.c_str(), FILE_READ);
        if (!f)
        {
            SLOG("[SDUploader] Cannot open: %s\n", fullPath.c_str());
            continue;
        }

        size_t fileSize = f.size();
        if (fileSize == 0)
        {
            f.close();
            SD.remove(fullPath.c_str());
            continue;
        }
        bool oversized = (fileSize > SD_UPLOADER_MAX_FILE_SIZE);
        if (oversized)
        {
            SLOG("[SDUploader] Oversized %s (%u bytes), deleting\n",
                 fullPath.c_str(), (unsigned)fileSize);
            f.close();
            SD.remove(fullPath.c_str());
            continue;
        }

        size_t freeHeap = ESP.getFreeHeap();
        SLOG("[SDUploader] Streaming %u bytes from %s, heap=%u\n",
             (unsigned)fileSize, fullPath.c_str(), (unsigned)freeHeap);

        if (freeHeap < (fileSize + 32768U))
        {
            SLOG("[SDUploader] Skip %s (insufficient heap)\n", fullPath.c_str());
            f.close();
            continue;
        }

        processed++;
        bool sent = _sduploader_sendFileWithRetry(f, fileSize, name.c_str());
        _sduploader_saveStatusCsv(name.c_str(), fileSize, sent);
        if (sent || oversized)
        {
            SD.remove(fullPath.c_str());
            SLOG("[SDUploader] Deleted: %s (sent=%d oversized=%d)\n",
                 fullPath.c_str(), sent, oversized);
            if (sent)
                success++;
        }

        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(100)); // jeda antar file
    }

    root.close();
    digitalWrite(SD_CS_PIN, HIGH);
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    SPI.transfer(0xFF); // dummy clock agar SD lepaskan MISO
    SPI.endTransaction();
    vTaskDelay(pdMS_TO_TICKS(10));
    digitalWrite(ETH_CS, HIGH);
    SLOG("[SDUploader] Done: %d/%d files sent\n", success, processed);
}

// ─── FreeRTOS Task ────────────────────────────────────────────────────────────

static void sdUploaderTask(void *pvParameters)
{
    vTaskDelay(pdMS_TO_TICKS(5000)); // tunggu sistem siap
    while (true)
    {
        sdUploaderRun();
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(SD_UPLOADER_INTERVAL_MS));
    }
}

// Panggil sekali dari setup()
inline void sdUploaderStart()
{
    xTaskCreatePinnedToCore(
        sdUploaderTask,
        "SDUploader",
        SD_UPLOADER_TASK_STACK,
        nullptr,
        SD_UPLOADER_TASK_PRIO,
        nullptr,
        1); // core 1
}

#endif