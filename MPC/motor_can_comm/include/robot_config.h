#pragma once

// Set these to the CAN IDs configured on the two VESCs.
constexpr uint8_t LEFT_VESC_CAN_ID = 1;
constexpr uint8_t RIGHT_VESC_CAN_ID = 2;

// Chassis and empirically calibrated VESC speed conversion.
constexpr float WHEEL_CIRCUMFERENCE_M = 0.26075f;
constexpr float TRACK_WIDTH_M = 0.40f;
// 3000 ERPM produced about 10.1 wheel revolutions in 19.33 seconds.
constexpr float ERPM_PER_WHEEL_RPM = 95.7f;

// Use -1 for a motor whose positive ERPM makes its wheel travel backward.
constexpr int8_t LEFT_MOTOR_DIRECTION = 1;
constexpr int8_t RIGHT_MOTOR_DIRECTION = 1;

constexpr float METERS_PER_FOOT = 0.3048f;
constexpr float MAX_WHEEL_SPEED_FPS = 5.25f;
constexpr float MAX_WHEEL_SPEED_MPS =
    MAX_WHEEL_SPEED_FPS * METERS_PER_FOOT;
constexpr float MAX_WHEEL_DECEL_MPS2 = 0.8f;
constexpr float MAX_DISTANCE_FT = 16.0f;
constexpr float MAX_ANGLE_DEG = 720.0f;
constexpr float POSITION_PID_KP = 1.0f;
constexpr float POSITION_PID_KI = 0.05f;
constexpr float POSITION_PID_KD = 0.08f;
constexpr float POSITION_PID_MAX_INTEGRAL = 1.0f;
constexpr float POSITION_TOLERANCE_M = 0.01f;
constexpr uint32_t TELEMETRY_TIMEOUT_MS = 500;
constexpr uint32_t CAN_COMMAND_PERIOD_MS = 100;