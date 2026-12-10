#pragma once

#include <Arduino.h>
#include <FlexCAN_T4.h>

struct BmsStatus {
    bool hasBatteryStatus;
    bool hasCellVoltage;
    bool hasCellTemperature;
    uint32_t lastBatteryStatusMs;
    uint32_t lastCellVoltageMs;
    uint32_t lastCellTemperatureMs;
    float batteryVoltageV;
    float batteryCurrentA;
    uint8_t stateOfChargePct;
    uint16_t dischargeHours;
    float maxCellVoltMV;
    float minCellVoltMV;
    uint8_t maxCellVoltNo;
    uint8_t minCellVoltNo;
    float maxCellTempC;
    float minCellTempC;
    float avgCellTempC;
    uint8_t maxCellTempNo;
    uint8_t minCellTempNo;
};

void bmsProcessCanMessage(const CAN_message_t &message);
BmsStatus bmsGetStatus();
void bmsPrintTelemetry(Stream &port);