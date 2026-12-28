# ESP32 Smart Irrigation

**Soil moisture + tank level → configurable watering controller**

An ESP32 firmware prototype that combines two sensor inputs, explicit operating modes and a local Arabic dashboard. It demonstrates how a small controller can separate sensing, control decisions, configuration and status/history rather than hard-coding a single threshold.

[**Open the interactive browser preview →**](https://boodybo.github.io/esp32-smart-irrigation/) · [Preview source](docs/index.html)

> **Browser preview only.** It does not communicate with physical hardware.

## What this project demonstrates

- Median ADC sampling and ultrasonic distance measurement.
- Hysteresis, a low-water interlock, watering/soak cycles, and manual/automatic/off states.
- Persistent configuration with Preferences and a 120-record history.
- REST-style local routes for status, history, settings and actions.

## Firmware overview

```text
Soil ADC / ultrasonic → sampleSensors() → control() → pump relay
                                 ↓
                           logSample() → dashboard
                 Preferences ← config/actions ← local browser
```

- [`SmartIrrigation_V12/SmartIrrigation_V12.ino`](SmartIrrigation_V12/SmartIrrigation_V12.ino)

## Scope and hardware requirements

A local-access irrigation-controller prototype integrating soil moisture measurement, ultrasonic tank level sensing and relay-based pump control. The ESP32 hosts a local Arabic web interface for configuration, status and history.

## Hardware (as configured in the firmware)
| Signal | GPIO |
| --- | --- |
| Analog soil moisture | 32 |
| Pump relay control | 14 |
| Ultrasonic TRIG | 25 |
| Ultrasonic ECHO | 26 |

Use an appropriate relay driver, rated supply and protection for the pump; never connect motor power directly to ESP32. The ESP32's GPIOs are 3.3 V; level-shift a 5 V ultrasonic ECHO before connecting.

## Getting started
1. Install Arduino IDE and the ESP32 Arduino board package.
2. Open SmartIrrigation_V12/SmartIrrigation_V12.ino and select your compatible ESP32 board.
3. Set a new private AP_PASS (the repository contains an intentionally non-secret example password); adapt pins, relay polarity and calibration for your own hardware.
4. Build/upload and connect to the Smart-Irrigation access point, then open its local IP (typically 192.168.4.1).
5. Calibrate tank depth, sensor limits and relay polarity with the pump disconnected, then check the control logic with safe supervised loads.

## Status
Source based on the local V12 implementation. AP name and password have been replaced with generic demo values for publication. Compiled successfully locally using Arduino CLI, the classic ESP32 Dev Module target (esp32:esp32:esp32), and Arduino-ESP32 core 3.3.8. Not hardware-tested or flashed in this preparation pass. Prototype, not a certified or production-ready controller.

## Browser demonstration

Open docs/index.html in a modern browser for a standalone demonstration with fabricated sample readings. The demo replaces device API calls with a local mock and blocks network connections via browser Content Security Policy. Controls change simulation state only and cannot operate hardware; no session data is collected or transmitted. JavaScript parsing and simulated routes were tested using Node.js. The demo is also available on GitHub Pages.
