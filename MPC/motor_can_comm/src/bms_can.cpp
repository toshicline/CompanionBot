#include <Arduino.h>
#include "bms_can.h"

namespace {

constexpr uint32_t BMS_BATTERY_STATUS_ID = 0x02F4;
constexpr uint32_t BMS_CELL_VOLTAGE_ID = 0x04F4;
constexpr uint32_t BMS_CELL_TEMPERATURE_ID = 0x05F4;
constexpr uint32_t BMS_ALARM_INFO_ID = 0x07F4;

BmsStatus g_bmsStatus{};

uint16_t readUint16LE(const uint8_t *bytes, size_t offset) {
    return static_cast<uint16_t>(
        bytes[offset] | (static_cast<uint16_t>(bytes[offset + 1]) << 8));
}

}

void bmsProcessCanMessage(const CAN_message_t &message) {
    if (message.flags.extended || message.len != 8) {
        return;
    }

    const uint32_t now = millis();
    switch (message.id) {
        case BMS_BATTERY_STATUS_ID: {
            const uint16_t rawVoltage = readUint16LE(message.buf, 0);
            const uint16_t rawCurrent = readUint16LE(message.buf, 2);
            g_bmsStatus.batteryVoltageV =
                static_cast<float>(rawVoltage) * 0.1f;
            g_bmsStatus.batteryCurrentA =
                static_cast<float>(rawCurrent) * 0.1f - 400.0f;
            g_bmsStatus.stateOfChargePct = message.buf[4];
            g_bmsStatus.dischargeHours = readUint16LE(message.buf, 6);
            g_bmsStatus.hasBatteryStatus = true;
            g_bmsStatus.lastBatteryStatusMs = now;
            break;
        }
        case BMS_CELL_VOLTAGE_ID: {
            const uint16_t rawMaxVolt = readUint16LE(message.buf, 0);
            const uint16_t rawMinVolt = readUint16LE(message.buf, 4);
            g_bmsStatus.maxCellVoltMV = static_cast<float>(rawMaxVolt);
            g_bmsStatus.minCellVoltMV = static_cast<float>(rawMinVolt);
            g_bmsStatus.maxCellVoltNo = message.buf[2];
            g_bmsStatus.minCellVoltNo = message.buf[6];
            g_bmsStatus.hasCellVoltage = true;
            g_bmsStatus.lastCellVoltageMs = now;
            break;
        }
        case BMS_CELL_TEMPERATURE_ID: {
            g_bmsStatus.maxCellTempC =
                static_cast<float>(message.buf[0]) - 50.0f;
            g_bmsStatus.maxCellTempNo = message.buf[1];
            g_bmsStatus.minCellTempC =
                static_cast<float>(message.buf[2]) - 50.0f;
            g_bmsStatus.minCellTempNo = message.buf[3];
            g_bmsStatus.avgCellTempC =
                static_cast<float>(message.buf[4]) - 50.0f;
            g_bmsStatus.hasCellTemperature = true;
            g_bmsStatus.lastCellTemperatureMs = now;
            break;
        }
        case BMS_ALARM_INFO_ID:
            break;
        default:
            break;
    }
}

BmsStatus bmsGetStatus() {
    return g_bmsStatus;
}

void bmsPrintTelemetry(Stream &port) {
    const BmsStatus battery = bmsGetStatus();
    if (!battery.hasBatteryStatus) {
        port.println("BMS,unavailable");
        return;
    }
    if (millis() - battery.lastBatteryStatusMs > 1000U) {
        port.println("BMS,stale");
        return;
    }

    port.print("BMS,");
    port.print(battery.stateOfChargePct);
    port.print(',');
    port.print(battery.batteryVoltageV, 1);
    port.print(',');
    port.print(battery.batteryCurrentA, 1);
    port.print(',');
    port.println(battery.avgCellTempC, 1);
}