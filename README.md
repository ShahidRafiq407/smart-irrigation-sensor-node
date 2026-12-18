# Smart Irrigation Sensor Node

ESP32-S3 firmware for irrigated soil monitoring, using a capacitive moisture probe and a DS18B20 temperature sensor.

**Full build guide:** wiring, parts list, firmware notes and bench photos are in the [complete Smart Irrigation Sensor Node guide on SMB Robotics](https://smbrobotic.com/robotics-build-guides/smart-irrigation-sensor-node/).

**Stage** · Firmware prototype

## System overview

```mermaid
flowchart TD
    n0["Moisture and temperature sensors"] --> n1["ESP32-S3 acquisition"]
    n1["ESP32-S3 acquisition"] --> n2["Saved calibration curve"]
    n2["Saved calibration curve"] --> n3["Calibrated soil readings"]
```

## Project notes

- The node supports multipoint calibration of the moisture probe and saves calibration data across restarts.
- This sensing node is separate from the KiCad tubewell switching board.

## Components

| Component | Use | Verified model or detail |
| --- | --- | --- |
| ESP32-S3 DevKitC-1 | Runs moisture calibration and sensor reads | PlatformIO esp32-s3-devkitc-1 target |
| Capacitive soil moisture probe | Provides a raw analog moisture indication | Multipoint calibration in firmware |
| DS18B20 | Provides soil temperature | OneWire interface |

## Pin assignments

| Board | Signal | Pin | Notes |
| --- | --- | --- | --- |
| ESP32-S3 DevKitC-1 | Soil moisture ADC input | GPIO4 | Capacitive sensor measurement channel. |
| ESP32-S3 DevKitC-1 | DS18B20 OneWire bus | GPIO5 | Controller data pin for the temperature sensor. |

## Setup and verification

1. Build the ESP32-S3 firmware and open its USB serial console.
2. Collect separate dry and wet sensor readings and use the project's serial calibration workflow to record them.
3. Restart the controller and verify that stored calibration remains in use.

## Configuration notes

- Pin source: src/main.cpp, SHA-256 prefix 1f097e98ad23. This is the sensing node and its calibration firmware.

## Source files

- [source/firmware/platformio.ini](source/firmware/platformio.ini)
- [source/firmware/src/main.cpp](source/firmware/src/main.cpp)
- [source/platformio.ini](source/platformio.ini)
- [source/src/main.cpp](source/src/main.cpp)

## Release notes

- This is the ESP32-S3 sensor node firmware and its PlatformIO configuration. The pump controller is a separate project board.

## Built by SMB Robotics

This project was built and tested by [SMB Robotics](https://smbrobotic.com/), an engineering team in Pakistan. Browse more open builds in our [ESP32 project ideas we have actually built](https://smbrobotic.com/esp32-project-ideas/). Need a custom version? See our [custom robotics services](https://smbrobotic.com/custom-robotics-services/) and [custom PCB design services](https://smbrobotic.com/custom-pcb-design-services/).
