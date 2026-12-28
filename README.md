# ESP32 Smart Irrigation

![System overview: soil and tank inputs, control decisions, and relay/dashboard outputs](readme-assets/overview.svg)

**Embedded systems · Sensor fusion · ESP32 local web interface**

[**Explore the interactive browser demo →**](https://boodybo.github.io/esp32-smart-irrigation/) · [Firmware](SmartIrrigation_V12/SmartIrrigation_V12.ino) · [Demo source](docs/index.html)

> [!NOTE]
> The browser demo is a standalone simulation with fabricated readings. It cannot operate a real pump, connect to devices or transmit session data.

## 01 · System architecture

Two sensor channels feed a state-based controller. A separate local interface handles settings, status and logging.

```mermaid
flowchart TD
    A["Soil moisture ADC"]:::input --> C["sampleSensors()<br/>Median ADC and percent"]:::logic
    B["Ultrasonic tank sensor"]:::input --> C
    C --> D["control()<br/>Mode, demand, timers"]:::logic
    E["Preferences<br/>Calibration and settings"]:::data --> D
    D --> F["Pump relay output"]:::output
    D --> G["Status and reason"]:::output
    C --> H["120-record history"]:::data
    G --> H
    H --> I["Local Arabic dashboard"]:::output
    G --> I
    I --> J["Configuration and manual requests"]:::input
    J --> E
    J --> D
    classDef input fill:#123E43,stroke:#2DD4BF,color:#E6FFFB,stroke-width:2px
    classDef logic fill:#173C62,stroke:#60A5FA,color:#EFF6FF,stroke-width:2px
    classDef data fill:#553E20,stroke:#F59E0B,color:#FFF7DB,stroke-width:2px
    classDef output fill:#184A36,stroke:#4ADE80,color:#ECFDF5,stroke-width:2px
    classDef guard fill:#334155,stroke:#94A3B8,color:#F1F5F9,stroke-width:2px
```

**Color key:** Teal = input · Blue = processing · Amber = settings/storage · Green = output · Slate = constraints

## 02 · Control flow

This is a **simplified firmware state flow**, not a wiring diagram or safety certification.

```mermaid
flowchart TD
    S["Control tick"]:::input --> M{"Manual mode?"}:::logic
    M -- Yes --> R["Apply manual pump request"]:::output
    M -- No --> O{"Storage OK and mode enabled?"}:::logic
    O -- No --> X["Stop pump / show reason"]:::guard
    O -- Yes --> V{"Sensors valid and water adequate?"}:::logic
    V -- No --> X
    V -- Yes --> W{"Pump already running?"}:::logic
    W -- Yes --> T{"Burst elapsed or demand ended?"}:::logic
    T -- No --> K["Keep watering"]:::output
    T -- Yes --> P["Stop pump and evaluate cycle state"]:::logic
    W -- No --> Y{"Demand, soak and cycle limits permit?"}:::logic
    P --> Y
    Y -- Yes --> Z["Start watering cycle"]:::output
    Y -- No --> Q["Remain stopped / report reason"]:::guard
    classDef input fill:#123E43,stroke:#2DD4BF,color:#E6FFFB,stroke-width:2px
    classDef logic fill:#173C62,stroke:#60A5FA,color:#EFF6FF,stroke-width:2px
    classDef data fill:#553E20,stroke:#F59E0B,color:#FFF7DB,stroke-width:2px
    classDef output fill:#184A36,stroke:#4ADE80,color:#ECFDF5,stroke-width:2px
    classDef guard fill:#334155,stroke:#94A3B8,color:#F1F5F9,stroke-width:2px
```

> [!IMPORTANT]
> Manual mode follows the manual pump request independently of automatic sensor and storage checks. Test with the pump disconnected and provide independent hardware protection.

## 03 · Controller capabilities

| Feature | Implementation |
| --- | --- |
| Sensor acquisition | Median ADC soil sampling; ultrasonic distance measurement |
| Automatic operation | Soil hysteresis, tank-level interlock, watering/soak cycles and cycle limit |
| Modes | Automatic, manual and off |
| Local interface | Arabic browser panel; status, history, configuration and action routes |
| Persistence | Preferences configuration and a 120-record ring buffer |

## 04 · Hardware interface

| Signal | GPIO |
| --- | --- |
| Analog soil moisture | 32 |
| Pump relay control | 14 |
| Ultrasonic TRIG | 25 |
| Ultrasonic ECHO | 26 |

Use an appropriate relay driver, rated supply and protection for the pump; never connect motor power directly to ESP32. The GPIOs are 3.3 V; level-shift a 5 V ultrasonic ECHO before connecting.

## 05 · Build and try

1. Install Arduino IDE and the ESP32 Arduino board package.
2. Open [`SmartIrrigation_V12.ino`](SmartIrrigation_V12/SmartIrrigation_V12.ino) and select your compatible ESP32 board.
3. Set a new private AP_PASS (the published example is intentionally non-secret); adapt pins, relay polarity and sensor calibration.
4. Build and run on a supervised test bench, with the pump disconnected. Connect to the device access point and open the local IP (typically `192.168.4.1`).
5. Verify tank depth, sensor limits, relay polarity and state transitions using safe test loads before any physical pump use.

For a zero-hardware introduction: open [`docs/index.html`](docs/index.html) or the [live simulation](https://boodybo.github.io/esp32-smart-irrigation/). The JavaScript uses local mock routes and a network-blocking Content Security Policy.

## 06 · Verification and boundaries

| Check | Status |
| --- | --- |
| Arduino CLI compilation | **Passed**: ESP32 Dev Module, Arduino-ESP32 core 3.3.8 |
| Standalone UI JavaScript / mock routes | **Passed** syntax and simulated-route checks |
| Hardware flashing, real pump or sensor calibration | **Not verified** in this preparation pass |

Source based on the local V12 implementation. AP name and password were replaced by generic demo values for publication. This is an educational prototype, not a certified or production-ready water controller.
