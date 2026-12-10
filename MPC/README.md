# Teensy 4.1 Hardware Abstraction Layer

PlatformIO firmware for terminal-driven differential-drive motion using a Dual FSESC 4.20A motor controller and JKBMS 

## Project layout

- `motor_control.cpp` VESC CAN communication and wheel motion control.
- `bms_can.cpp` JK-B1A8S-10P-HC BMS CAN receiver and telemetry decoding.
- `hardware_fault_detection.cpp` checks for fresh motor telemetry before motion and stops active motion if telemetry or the motion deadline times out.
- `main.cpp` handles serial commands and calls both modules.

## Terminal commands

- `move <distance_ft> <angle_deg> <speed_ftps> [wait_s]`
- `test <left_speed_ftps> <right_speed_ftps>`
- `status [odometry distance (ft), odometry angle, charge, voltage, current]`
- `battery [charge, voltage, current, cell temp]`
- `stop`
- `help`