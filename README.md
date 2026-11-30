# Smart Irrigation Sensor Node

ESP32-S3 firmware for irrigated soil monitoring, using a capacitive moisture probe and a DS18B20 temperature sensor.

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
