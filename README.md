# ESP32 Multitasking Sensor Hub — Week 3

**Topic:** Storage and Connectivity  
**Platform:** ESP32 DevKit (Wokwi simulator)  
**Framework:** Arduino with FreeRTOS

## Overview

This project reads motion and temperature data from an MPU6050 sensor and processes it using separate FreeRTOS tasks. Week 3 adds local CSV logging with LittleFS, MQTT telemetry publishing, Wi-Fi/MQTT reconnection, and offline message buffering.

The firmware was developed and tested in the Wokwi simulator. The sensor values shown in the evidence are the configured simulator readings.

## Week 3 requirements

| Assignment requirement | Implementation and verification |
|---|---|
| Log readings to LittleFS with a timestamp and rotate the file when it gets large | Sensor records are appended to `/sensor.csv` with an `uptime_ms` timestamp. The log rotates at the configured 16 KB threshold to `/sensor_old.csv`, then a new CSV file is created. The Serial Monitor confirmed ` [LITTLEFS] Log rotated successfully`. |
| Publish readings to an MQTT broker from its own task | A dedicated `mqttPublisherTask` publishes JSON telemetry to the public HiveMQ broker. Successful connection and publishing were confirmed in the Serial Monitor. |
| Reconnect Wi-Fi and MQTT automatically and buffer data while offline | The MQTT task monitors Wi-Fi and MQTT connection state, retries connections, and leaves sensor readings in a FreeRTOS queue while offline. A deliberate disconnection test confirmed Wi-Fi recovery, MQTT recovery, and queued readings being published after reconnection. |
| Show the data arriving in an MQTT client | The HiveMQ WebSocket client received JSON messages on the configured telemetry topic. Example received messages are included below. |

## Hardware and Wokwi connections

| Component | ESP32 connection |
|---|---|
| MPU6050 SDA | GPIO 21 |
| MPU6050 SCL | GPIO 22 |
| MPU6050 VCC | 3.3 V |
| MPU6050 GND | GND |
| LED (with 220 Ω series resistor) | GPIO 2 |
| Pushbutton | GPIO 18 to GND, using `INPUT_PULLUP` |

The MPU6050 is detected at I²C address `0x68`.

## FreeRTOS task design

The firmware uses six application tasks:

| Task | Priority | Main responsibility |
|---|---:|---|
| Sensor acquisition | 4 | Reads the MPU6050 every 200 ms and sends independent copies to the reporting, logging, and MQTT queues. |
| MQTT publisher | 3 | Manages Wi-Fi/MQTT connections and publishes queued sensor readings. |
| Button event | 3 | Waits for a binary semaphore given by the GPIO 18 interrupt and reports the event. |
| Serial reporter | 2 | Prints the latest sensor sample and task timing information every 1,000 ms. |
| LittleFS logger | 2 | Writes queued sensor samples to the CSV log. |
| LED heartbeat | 1 | Toggles the LED every 500 ms. |

A mutex protects shared Serial output. Queues separate sensor acquisition from reporting, storage, and network publishing.

## LittleFS storage

The active file is `/sensor.csv` and the archive is `/sensor_old.csv`. Each CSV row contains:

- Sensor sequence number
- `uptime_ms` timestamp (milliseconds since ESP32 boot)
- Accelerometer X, Y, and Z values
- Gyroscope X, Y, and Z values
- Temperature

The rotation threshold is set by `LOG_ROTATE_BYTES` to 16 KB. When the next record would exceed the threshold, the previous active log is renamed to `/sensor_old.csv` and a fresh `/sensor.csv` is created with the CSV header.

**Timestamp note:** `uptime_ms` is a relative timestamp from boot, not a calendar date/time. The Wokwi simulation does not require a real-time clock for this implementation.

## MQTT configuration

The ESP32 publishes through:

| Setting | Value |
|---|---|
| Broker | `broker.hivemq.com` |
| ESP32 transport | MQTT over TCP |
| ESP32 port | `1883` |
| Topic | `wokwi/sensorhub/week3/esp32-7f3a/telemetry` |
| QoS | `0` |

The HiveMQ browser client connects to the same broker using its WebSocket endpoint on port `8000` (SSL disabled for this public endpoint) and subscribes to the exact topic above. The browser's WebSocket port is different from the ESP32's MQTT/TCP port.

### Example received MQTT payload

The HiveMQ client received messages in this JSON format:

```json
{
  "sequence": 93,
  "uptime_ms": 20063,
  "accel_x": 0.50,
  "accel_y": -0.25,
  "accel_z": 0.85,
  "gyro_x": 10.00,
  "gyro_y": 20.00,
  "gyro_z": 45.00,
  "temperature": 26.00
}
```

The values above are an example copied from a received message. Sequence numbers and uptime values change while the simulation runs.

## Verification results

The following results were observed during the Wokwi tests:

- MPU6050 detected at address `0x68`.
- Sensor acquisition ran at approximately 200 ms intervals.
- Serial reporting ran at approximately 1,000 ms intervals.
- LED heartbeat ran at approximately 500 ms intervals.
- MQTT publishing exceeded 300 messages in the normal run.
- MQTT buffer returned to zero during normal connected operation.
- MQTT queue overflow count: `0`.
- Logger queue overflow count: `0`.
- Sensor read error count: `0`.
- LittleFS rotation confirmation appeared in the Serial Monitor.
- During the deliberate recovery test, the firmware disconnected Wi-Fi/MQTT, buffered readings, reconnected Wi-Fi, reconnected MQTT, and resumed publishing queued readings. The captured test showed the queue growing to 96 messages while disconnected and then beginning to drain after reconnection.
- The HiveMQ WebSocket client displayed incoming JSON telemetry on the subscribed topic.

## Evidence screenshots

### 1. LittleFS rotation and MQTT publishing

This Serial Monitor capture shows the successful file-rotation message, 330 published MQTT messages, and zero queue overflows.

![LittleFS rotation and MQTT publishing](assets/01_littlefs_rotation_and_mqtt_publishing.webp)

### 2. MQTT queue processing and publishing

This capture shows buffered MQTT messages and subsequent published sequence numbers.

![MQTT queue and publishing](assets/02_mqtt_queue_and_publishing.webp)

### 3. HiveMQ received messages

The HiveMQ WebSocket client received the JSON telemetry shown in the example payload above. **Add a screenshot of the HiveMQ Messages panel here before final submission** so the received-data evidence is visible in the repository:

`assets/03_hivemq_received_messages.png`

### 4. Wi-Fi and MQTT reconnection

The deliberate recovery test was confirmed in the Serial Monitor with these messages:

```text
[TEST] Wi-Fi recovery successful
[MQTT] Connected successfully
[TEST] MQTT recovery successful
[TEST] Wi-Fi and MQTT recovery test completed
```

Add a screenshot of that Serial Monitor section as:

`assets/04_wifi_mqtt_reconnection.png`

## Project files

- `sketch.ino` — normal Week 3 firmware (without the temporary recovery-test trigger).
- `libraries.txt` — PubSubClient library dependency.
- `partitions.csv` — LittleFS-compatible partition layout used in the Wokwi project.
- `assets/` — evidence screenshots.

## Running the project in Wokwi

1. Open the ESP32 project in Wokwi.
2. Use the supplied `sketch.ino`, `libraries.txt`, and `partitions.csv`.
3. Start the simulation and open the Serial Monitor at 115200 baud.
4. Wait for Wi-Fi and MQTT connection messages.
5. Open the HiveMQ WebSocket client, connect to `broker.hivemq.com:8000`, and subscribe to `wokwi/sensorhub/week3/esp32-7f3a/telemetry`.
6. Keep the simulation running to observe sensor reports, LittleFS logging, and MQTT messages.

> **Note:** The recovery-test sketch included during debugging was only used to deliberately interrupt Wi-Fi and verify recovery. The `sketch.ino` in this package is the normal firmware and does not intentionally disconnect the network when the button is pressed.

## Dependency

`PubSubClient@2.8.0`

The Wi-Fi, Wire, LittleFS, ESP timer, and FreeRTOS functionality is provided by the ESP32 Arduino environment.
