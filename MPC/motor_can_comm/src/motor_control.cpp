#include <Arduino.h>
#include <FlexCAN_T4.h>
#include <cmath>

#include "bms_can.h"
#include "motor_control.h"
#include "robot_config.h"

namespace {

constexpr uint8_t CAN_PACKET_SET_RPM = 3;
constexpr uint8_t CAN_PACKET_STATUS = 9;
constexpr uint32_t CAN_BAUD_RATE = 500000;
constexpr uint32_t MOTION_TIMEOUT_MARGIN_MS = 5000;
constexpr float MOTION_TIMEOUT_FACTOR = 3.0f;
constexpr float MAX_MOVE_WAIT_SECONDS = 300.0f;

static_assert(LEFT_VESC_CAN_ID != RIGHT_VESC_CAN_ID,
              "The left and right VESC CAN IDs must be different.");

FlexCAN_T4<CAN1, RX_SIZE_256, TX_SIZE_16> Can0;

struct WheelState {
    uint8_t canId;
    int8_t direction;
    float targetDistanceM = 0.0f;
    float measuredDistanceM = 0.0f;
    float measuredErpm = 0.0f;
    float odometryDistanceM = 0.0f;
    uint32_t lastStatusMs = 0;
    bool hasStatus = false;
    bool complete = false;
};

enum class MoveStage {
    None,
    Pivot,
    Drive,
};

WheelState leftWheel{LEFT_VESC_CAN_ID, LEFT_MOTOR_DIRECTION};
WheelState rightWheel{RIGHT_VESC_CAN_ID, RIGHT_MOTOR_DIRECTION};
bool motionActive = false;
MoveStage moveStage = MoveStage::None;
float moveDistanceM = 0.0f;
uint32_t lastCommandMs = 0;
uint32_t motionStartMs = 0;
uint32_t motionTimeoutMs = 0;
bool manualControlActive = false;
float manualLeftSpeedMps = 0.0f;
float manualRightSpeedMps = 0.0f;
float moveSpeedMps = 0.0f;

struct QueuedMove {
    bool active = false;
    uint32_t queuedAtMs = 0;
    uint32_t waitMs = 0;
    float distanceFt = 0.0f;
    float angleDeg = 0.0f;
    float speedFtps = 0.0f;
};

QueuedMove pendingMove{};

float motorErpmFromWheelSpeed(float wheelSpeedMps) {
    const float wheelRpm = wheelSpeedMps / WHEEL_CIRCUMFERENCE_M * 60.0f;
    return wheelRpm * ERPM_PER_WHEEL_RPM;
}

void sendRpmCommand(const WheelState &wheel, float wheelErpm) {
    const int32_t motorErpm = static_cast<int32_t>(
        lroundf(wheelErpm * static_cast<float>(wheel.direction)));
    const uint32_t canId = (static_cast<uint32_t>(CAN_PACKET_SET_RPM) << 8) | wheel.canId;

    CAN_message_t message;
    message.id = canId;
    message.flags.extended = 1;
    message.len = 4;
    message.buf[0] = static_cast<uint8_t>(motorErpm >> 24);
    message.buf[1] = static_cast<uint8_t>(motorErpm >> 16);
    message.buf[2] = static_cast<uint8_t>(motorErpm >> 8);
    message.buf[3] = static_cast<uint8_t>(motorErpm);
    if (!Can0.write(message)) {
        Serial.println("Error: CAN transmit queue is full.");
    }
}

float remainingDistance(const WheelState &wheel) {
    return wheel.targetDistanceM - wheel.measuredDistanceM;
}

float moveWheelSpeedTarget(const WheelState &wheel) {
    const float error = remainingDistance(wheel);
    if (fabsf(error) <= POSITION_TOLERANCE_M) {
        return 0.0f;
    }
    const float stoppingSpeed =
        sqrtf(2.0f * MAX_WHEEL_DECEL_MPS2 * fabsf(error));
    const float speed = fminf(moveSpeedMps, stoppingSpeed);
    return error < 0.0f ? -speed : speed;
}

bool wheelReachedTarget(const WheelState &wheel) {
    const float error = remainingDistance(wheel);
    return fabsf(error) <= POSITION_TOLERANCE_M ||
           error * wheel.targetDistanceM <= 0.0f;
}

void configureMoveTargets(float leftTargetM, float rightTargetM) {
    leftWheel.targetDistanceM = leftTargetM;
    rightWheel.targetDistanceM = rightTargetM;
    leftWheel.measuredDistanceM = 0.0f;
    rightWheel.measuredDistanceM = 0.0f;
    leftWheel.complete = fabsf(leftTargetM) <= POSITION_TOLERANCE_M;
    rightWheel.complete = fabsf(rightTargetM) <= POSITION_TOLERANCE_M;
}

void processStatusFrame(const CAN_message_t &message) {
    if (!message.flags.extended || message.len < 4) {
        return;
    }

    const uint8_t packetId = static_cast<uint8_t>((message.id >> 8) & 0xFF);
    const uint8_t controllerId = static_cast<uint8_t>(message.id & 0xFF);
    if (packetId != CAN_PACKET_STATUS) {
        return;
    }

    WheelState *wheel = nullptr;
    if (controllerId == leftWheel.canId) {
        wheel = &leftWheel;
    } else if (controllerId == rightWheel.canId) {
        wheel = &rightWheel;
    }
    if (wheel == nullptr) {
        return;
    }

    const int32_t motorErpm =
        (static_cast<int32_t>(message.buf[0]) << 24) |
        (static_cast<int32_t>(message.buf[1]) << 16) |
        (static_cast<int32_t>(message.buf[2]) << 8) |
        static_cast<int32_t>(message.buf[3]);
    const uint32_t now = millis();

    if (wheel->hasStatus) {
        const uint32_t elapsedMs = now - wheel->lastStatusMs;
        if (elapsedMs <= TELEMETRY_TIMEOUT_MS) {
            const float wheelRpm =
                wheel->measuredErpm / ERPM_PER_WHEEL_RPM;
            const float traveledM =
                wheelRpm * (WHEEL_CIRCUMFERENCE_M / 60.0f) *
                (static_cast<float>(elapsedMs) / 1000.0f);
            wheel->odometryDistanceM += traveledM;
            if (motionActive) {
                wheel->measuredDistanceM += traveledM;
            }
        }
    }

    wheel->measuredErpm = static_cast<float>(motorErpm) * static_cast<float>(wheel->direction);
    wheel->lastStatusMs = now;
    wheel->hasStatus = true;
}

}

bool mcQueueMove(float distanceFt, float angleDeg, float speedFtps,
                 float waitSeconds) {
    if (!isfinite(distanceFt) || !isfinite(angleDeg) ||
        !isfinite(speedFtps) || speedFtps <= 0.0f ||
        speedFtps > MAX_WHEEL_SPEED_FPS || !isfinite(waitSeconds) ||
        waitSeconds < 0.0f ||
        waitSeconds > MAX_MOVE_WAIT_SECONDS) {
        return false;
    }
    if (motionActive || manualControlActive || pendingMove.active) {
        return false;
    }
    pendingMove.active = true;
    pendingMove.queuedAtMs = millis();
    pendingMove.waitMs = static_cast<uint32_t>(waitSeconds * 1000.0f);
    pendingMove.distanceFt = distanceFt;
    pendingMove.angleDeg = angleDeg;
    pendingMove.speedFtps = speedFtps;
    return true;
}

void mcBeginMove(float distanceFt, float angleDeg, float speedFtps) {
    const uint32_t now = millis();
    const float distanceM = distanceFt * METERS_PER_FOOT;
    const float angleRad = angleDeg * PI / 180.0f;

    if (fabsf(distanceM) <= POSITION_TOLERANCE_M &&
        fabsf(angleDeg) <= 0.0001f) {
        mcStop("requested motion is zero");
        return;
    }
    if (!isfinite(speedFtps) || speedFtps <= 0.0f ||
        speedFtps > MAX_WHEEL_SPEED_FPS) {
        Serial.println("Error: move speed must be positive and within the configured limit.");
        mcStop("invalid move speed");
        return;
    }

    leftWheel.odometryDistanceM = 0.0f;
    rightWheel.odometryDistanceM = 0.0f;
    moveSpeedMps = speedFtps * METERS_PER_FOOT;
    moveDistanceM = distanceM;
    const float pivotWheelDistanceM = angleRad * TRACK_WIDTH_M;
    const bool pivotRequired =
        fabsf(pivotWheelDistanceM) > POSITION_TOLERANCE_M;
    float leftTargetM = distanceM;
    float rightTargetM = distanceM;
    if (pivotRequired) {
        moveStage = MoveStage::Pivot;
        leftTargetM = angleDeg < 0.0f ? -pivotWheelDistanceM : 0.0f;
        rightTargetM = angleDeg > 0.0f ? pivotWheelDistanceM : 0.0f;
    } else {
        moveStage = MoveStage::Drive;
    }
    configureMoveTargets(leftTargetM, rightTargetM);

    motionActive = !leftWheel.complete || !rightWheel.complete;
    manualControlActive = false;
    manualLeftSpeedMps = 0.0f;
    manualRightSpeedMps = 0.0f;
    lastCommandMs = 0;
    motionStartMs = now;

    if (!motionActive) {
        mcStop("requested motion is within tolerance");
        return;
    }

    if (pivotRequired) {
        Serial.print("pivoting ");
        Serial.print(angleDeg, 2);
        Serial.print(" deg ");
        Serial.print(" moving ");
    } else {
        Serial.print("moving both wheels ");
    }
    Serial.print(distanceFt, 2);
    Serial.print(" ft at ");
    Serial.print(speedFtps, 2);
    Serial.println(" ft/s.");
    const float pivotTravelM =
        pivotRequired ? fabsf(pivotWheelDistanceM) : 0.0f;
    const float nominalDurationSeconds =
        (pivotTravelM + fabsf(distanceM)) / moveSpeedMps;
    motionTimeoutMs = static_cast<uint32_t>(
        nominalDurationSeconds * 1000.0f * MOTION_TIMEOUT_FACTOR +
        static_cast<float>(MOTION_TIMEOUT_MARGIN_MS));
}

void mcBegin() {
    Can0.begin();
    Can0.setBaudRate(CAN_BAUD_RATE);
    Can0.setMaxMB(16);
    Can0.enableFIFO();
}

void mcProcessCanMessages() {
    CAN_message_t message;
    while (Can0.read(message)) {
        if (!message.flags.extended) {
            bmsProcessCanMessage(message);
        }
        processStatusFrame(message);
    }
}


bool mcSetWheelSpeeds(float leftSpeedMps, float rightSpeedMps) {
    if (!isfinite(leftSpeedMps) || !isfinite(rightSpeedMps) ||
        fabsf(leftSpeedMps) > MAX_WHEEL_SPEED_MPS ||
        fabsf(rightSpeedMps) > MAX_WHEEL_SPEED_MPS) {
        Serial.println(
            "Error: test wheel speeds must be finite and within the configured "
            "speed limit.");
        return false;
    }

    motionActive = false;
    manualControlActive = true;
    manualLeftSpeedMps = leftSpeedMps;
    manualRightSpeedMps = rightSpeedMps;
    lastCommandMs = millis();
    Serial.print("Test ERPM targets (left,right): ");
    Serial.print(lroundf(motorErpmFromWheelSpeed(leftSpeedMps) *
                         static_cast<float>(leftWheel.direction)));
    Serial.print(',');
    Serial.println(lroundf(motorErpmFromWheelSpeed(rightSpeedMps) *
                           static_cast<float>(rightWheel.direction)));
    return true;
}

void mcStop(const char *reason) {
    sendRpmCommand(leftWheel, 0.0f);
    sendRpmCommand(rightWheel, 0.0f);
    motionActive = false;
    moveStage = MoveStage::None;
    moveDistanceM = 0.0f;
    manualControlActive = false;
    manualLeftSpeedMps = 0.0f;
    manualRightSpeedMps = 0.0f;
    pendingMove.active = false;
    Serial.print("Stopped: ");
    Serial.println(reason);
}

void mcUpdate() {
    const uint32_t now = millis();
    if (pendingMove.active && now - pendingMove.queuedAtMs >= pendingMove.waitMs) {
        pendingMove.active = false;
        mcBeginMove(pendingMove.distanceFt, pendingMove.angleDeg,
                    pendingMove.speedFtps);
    }
    if (manualControlActive) {
        if (now - lastCommandMs < CAN_COMMAND_PERIOD_MS) {
            return;
        }
        if (manualLeftSpeedMps == 0.0f && manualRightSpeedMps == 0.0f) {
            mcStop("test command set to zero");
            return;
        }
        sendRpmCommand(
            leftWheel, motorErpmFromWheelSpeed(manualLeftSpeedMps));
        sendRpmCommand(
            rightWheel, motorErpmFromWheelSpeed(manualRightSpeedMps));
        lastCommandMs = now;
        return;
    }
    if (!motionActive) {
        return;
    }

    leftWheel.complete = leftWheel.complete || wheelReachedTarget(leftWheel);
    rightWheel.complete = rightWheel.complete || wheelReachedTarget(rightWheel);
    if (now - lastCommandMs < CAN_COMMAND_PERIOD_MS) {
        return;
    }

    if (leftWheel.complete && rightWheel.complete) {
        if (moveStage == MoveStage::Pivot) {
            moveStage = MoveStage::Drive;
            configureMoveTargets(moveDistanceM, moveDistanceM);
        } else {
            mcStop("individual wheel targets reached");
            return;
        }
    }
    if (leftWheel.complete && rightWheel.complete) {
        mcStop("individual wheel targets reached");
        return;
    }
    const float leftTargetSpeed =
        leftWheel.complete ? 0.0f : moveWheelSpeedTarget(leftWheel);
    const float rightTargetSpeed =
        rightWheel.complete ? 0.0f : moveWheelSpeedTarget(rightWheel);
    sendRpmCommand(
        leftWheel, motorErpmFromWheelSpeed(leftTargetSpeed));
    sendRpmCommand(
        rightWheel, motorErpmFromWheelSpeed(rightTargetSpeed));
    lastCommandMs = now;
}

MotorControlStatus mcGetStatus() {
    const float distanceM =
        (leftWheel.odometryDistanceM + rightWheel.odometryDistanceM) * 0.5f;
    const float angleDeg =
        (rightWheel.odometryDistanceM - leftWheel.odometryDistanceM) /
        TRACK_WIDTH_M * 180.0f / PI;
    return {
        leftWheel.lastStatusMs,
        rightWheel.lastStatusMs,
        motionStartMs,
        motionTimeoutMs,
        leftWheel.hasStatus,
        rightWheel.hasStatus,
        motionActive,
        manualControlActive,
        distanceM,
        angleDeg,
    };
}
