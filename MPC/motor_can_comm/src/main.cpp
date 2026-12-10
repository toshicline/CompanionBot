#include <Arduino.h>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "bms_can.h"
#include "hardware_fault_detection.h"
#include "motor_control.h"
#include "robot_config.h"

namespace {

constexpr size_t SERIAL_LINE_SIZE = 96;

char serialLine[SERIAL_LINE_SIZE];
size_t serialLineLength = 0;
char uartLine[SERIAL_LINE_SIZE];
size_t uartLineLength = 0;
bool serialConnectionReported = false;

bool parseFiniteFloat(char *text, float &value) {
    char *end = nullptr;
    const float parsed = strtof(text, &end);
    if (text == end || *end != '\0' || !isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

void printHelp(Stream &port) {
    port.println("Commands:");
    port.println("  move <distance_ft> <angle_deg> <speed_ftps> [wait_s]");
    port.println("  test <left_speed_ftps> <right_speed_ftps>");
    port.println("  status");
    port.println("  battery");
    port.println("  stop");
    port.println("  help");
    port.println("Positive angle turns left (counter-clockwise).");
    port.println("Use 'test 0 0' to command both test motors to zero; 'stop' stops immediately.");
}

void printStatus(Stream &port) {
    const MotorControlStatus status = mcGetStatus();
    const BmsStatus battery = bmsGetStatus();
    const uint32_t now = millis();
    if (!status.leftHasStatus || !status.rightHasStatus ||
        now - status.leftLastStatusMs > TELEMETRY_TIMEOUT_MS ||
        now - status.rightLastStatusMs > TELEMETRY_TIMEOUT_MS) {
        port.println("ERR,telemetry_stale");
        return;
    }

    port.print("STATUS,");
    port.print(status.odometryDistanceM / METERS_PER_FOOT, 3);
    port.print(',');
    port.print(status.odometryAngleDeg, 2);
    if (battery.hasBatteryStatus) {
        port.print(',');
        port.print(battery.stateOfChargePct);
        port.print(',');
        port.print(battery.batteryVoltageV, 1);
        port.print(',');
        port.print(battery.batteryCurrentA, 1);
    } else {
        port.print(",-1,-1,-1");
    }
    port.println();
}

void handleCommand(Stream &port, char *line) {
    char *context = nullptr;
    char *command = strtok_r(line, " \t", &context);
    if (command == nullptr) {
        return;
    }

    if (strcmp(command, "help") == 0) {
        printHelp(port);
    } else if (strcmp(command, "status") == 0) {
        printStatus(port);
    } else if (strcmp(command, "battery") == 0 || strcmp(command, "bms") == 0) {
        bmsPrintTelemetry(port);
    } else if (strcmp(command, "stop") == 0) {
        mcStop("terminal command");
    } else if (strcmp(command, "test") == 0) {
        char *leftSpeedText = strtok_r(nullptr, " \t", &context);
        char *rightSpeedText = strtok_r(nullptr, " \t", &context);
        char *extra = strtok_r(nullptr, " \t", &context);
        float leftSpeedFtps = 0.0f;
        float rightSpeedFtps = 0.0f;
        if (leftSpeedText == nullptr || rightSpeedText == nullptr ||
            extra != nullptr ||
            !parseFiniteFloat(leftSpeedText, leftSpeedFtps) ||
            !parseFiniteFloat(rightSpeedText, rightSpeedFtps)) {
            port.println("ERR,usage_test,left_speed_ftps,right_speed_ftps");
            return;
        }
        if (fabsf(leftSpeedFtps) > MAX_WHEEL_SPEED_FPS ||
            fabsf(rightSpeedFtps) > MAX_WHEEL_SPEED_FPS) {
            port.println("ERR,test_speed_exceeds_limit");
            return;
        }
        if (hfdCanStartMove(mcGetStatus(), millis())) {
            mcSetWheelSpeeds(leftSpeedFtps * METERS_PER_FOOT,
                             rightSpeedFtps * METERS_PER_FOOT);
        }
    } else if (strcmp(command, "move") == 0) {
        char *distanceFtText = strtok_r(nullptr, " \t", &context);
        char *angleText = strtok_r(nullptr, " \t", &context);
        char *speedText = strtok_r(nullptr, " \t", &context);
        char *waitText = strtok_r(nullptr, " \t", &context);
        char *extra = strtok_r(nullptr, " \t", &context);
        float distanceFt = 0.0f;
        float angleDeg = 0.0f;
        float speedFtps = 0.0f;
        float waitSeconds = 0.0f;
        if (distanceFtText == nullptr || angleText == nullptr ||
            speedText == nullptr ||
            (waitText != nullptr && !parseFiniteFloat(waitText, waitSeconds)) ||
            extra != nullptr ||
            !parseFiniteFloat(distanceFtText, distanceFt) ||
            !parseFiniteFloat(angleText, angleDeg) ||
            !parseFiniteFloat(speedText, speedFtps)) {
            port.println("ERR,usage_move,distance_ft,angle_deg,speed_ftps,[wait_s]");
            return;
        }
        if (waitSeconds < 0.0f || waitSeconds > 300.0f) {
            port.println("ERR,move_wait_exceeds_limit");
            return;
        }
        if (fabsf(speedFtps) <= 0.0f ||
            speedFtps > MAX_WHEEL_SPEED_FPS ||
            fabsf(distanceFt) > MAX_DISTANCE_FT ||
            fabsf(angleDeg) > MAX_ANGLE_DEG) {
            port.println("ERR,move_exceeds_limit");
            return;
        }
        if (!hfdCanStartMove(mcGetStatus(), millis())) {
            return;
        }
        if (waitSeconds > 0.0f) {
            if (!mcQueueMove(distanceFt, angleDeg, speedFtps, waitSeconds)) {
                port.println("ERR,move_queued");
            } else {
                port.print("QUEUED_MOVE,");
                port.print(distanceFt, 3);
                port.print(',');
                port.print(angleDeg, 2);
                port.print(',');
                port.print(speedFtps, 2);
                port.print(',');
                port.print(waitSeconds, 2);
                port.println();
            }
            return;
        }
        mcBeginMove(distanceFt, angleDeg, speedFtps);
    } else {
        port.println("ERR,unknown_command");
    }
}

void readSerialInput(Stream &port, char *line, size_t &lineLength) {
    while (port.available() > 0) {
        const char incoming = static_cast<char>(port.read());
        if (incoming == '\r') {
            continue;
        }
        if (incoming == '\n') {
            line[lineLength] = '\0';
            handleCommand(port, line);
            lineLength = 0;
        } else if (lineLength < SERIAL_LINE_SIZE - 1) {
            line[lineLength++] = incoming;
        } else {
            lineLength = 0;
            port.println("ERR,input_line_too_long");
        }
    }
}

}

void setup() {
    Serial.begin(115200);
    Serial1.begin(115200);
    mcBegin();
}

void loop() {
    if (Serial && !serialConnectionReported) {
        Serial.println("USB serial monitor connected at 115200 baud.");
        printHelp(Serial);
        serialConnectionReported = true;
    }
    mcProcessCanMessages();
    mcProcessCanMessages();
    readSerialInput(Serial, serialLine, serialLineLength);
    readSerialInput(Serial1, uartLine, uartLineLength);

    const char *fault =
        hfdGetActiveFault(mcGetStatus(), millis());
    if (fault != nullptr) {
        mcStop(fault);
    } else {
        mcUpdate();
    }

    static uint32_t lastBatteryTelemetryMs = 0;
    if (millis() - lastBatteryTelemetryMs >= 1000U) {
        lastBatteryTelemetryMs = millis();
        bmsPrintTelemetry(Serial1);
    }
}
