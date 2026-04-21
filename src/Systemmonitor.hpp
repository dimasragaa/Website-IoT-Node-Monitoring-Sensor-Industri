#ifndef SYSTEM_MONITOR_HPP
#define SYSTEM_MONITOR_HPP
#include <Arduino.h>
#include "esp_system.h"
#include "esp_heap_caps.h"

extern TaskHandle_t Task_Core0_Network;
extern TaskHandle_t Task_Core1_DataAcquisition;
extern TaskHandle_t Task_Core1_ModbusClient;
extern TaskHandle_t Task_Core1_DataLogger;
extern TaskHandle_t Task_Core0_HTTPSend;

class SystemMonitor
{
public:
    SystemMonitor() {}
    void printCurrent()
    {
        uint32_t freeHeap = ESP.getFreeHeap();
        uint32_t totalHeap = ESP.getHeapSize();
        uint32_t minFreeHeap = ESP.getMinFreeHeap();
        uint32_t maxAllocHeap = ESP.getMaxAllocHeap();
        uint8_t heapPct = (totalHeap > 0) ? ((totalHeap - freeHeap) * 100) / totalHeap : 0;

        Serial.println(F("        [ RAM & SYSTEM MONITOR ]       "));
        Serial.println(F(">> 1. DYNAMIC MEMORY (HEAP)"));
        Serial.printf("   - Total Heap   : %u bytes\n", totalHeap);
        Serial.printf("   - Used Heap    : %u bytes (%u%%)\n", totalHeap - freeHeap, heapPct);
        Serial.printf("   - Free Heap    : %u bytes\n", freeHeap);
        Serial.printf("   - Lowest Free  : %u bytes (History)\n", minFreeHeap);
        Serial.printf("   - Largest Block: %u bytes (Max continuous space)\n", maxAllocHeap);

        Serial.println(F("\n>> 2. TASK STACK ALLOCATIONS (Remaining Free Space)"));
        if (Task_Core0_Network)
            Serial.printf("   - Network Task     : %u bytes free\n", uxTaskGetStackHighWaterMark(Task_Core0_Network));
        if (Task_Core1_DataAcquisition)
            Serial.printf("   - Data Acq Task    : %u bytes free\n", uxTaskGetStackHighWaterMark(Task_Core1_DataAcquisition));
        if (Task_Core1_ModbusClient)
            Serial.printf("   - Modbus Task      : %u bytes free\n", uxTaskGetStackHighWaterMark(Task_Core1_ModbusClient));
        if (Task_Core1_DataLogger)
            Serial.printf("   - Data Logger Task : %u bytes free\n", uxTaskGetStackHighWaterMark(Task_Core1_DataLogger));
        if (Task_Core0_HTTPSend)
            Serial.printf("   - HTTP Send Task   : %u bytes free\n", uxTaskGetStackHighWaterMark(Task_Core0_HTTPSend));

        if (ESP.getPsramSize() > 0)
        {
            Serial.printf("\n>> PSRAM: %u / %u bytes\n", ESP.getFreePsram(), ESP.getPsramSize());
        }
        Serial.printf("\n>> UPTIME: %lu sec | TASKS ACTIVE: %u\n", millis() / 1000, uxTaskGetNumberOfTasks());
    }
    void checkAndPrintWarnings()
    {
        if (ESP.getFreeHeap() < 10240)
        {
            Serial.printf("⚠️ LOW MEMORY: %u bytes left!\n", ESP.getFreeHeap());
        }
        UBaseType_t stackLeft = uxTaskGetStackHighWaterMark(NULL);
        if (stackLeft < 500)
        {
            Serial.printf("⚠️ LOW STACK: %u bytes left!\n", stackLeft);
        }
    }
    void begin()
    {
    }
};

#endif