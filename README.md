# ESP32 Multitasking Sensor Hub
## Week 4 – Watchdog, Stack Monitoring and Optimization

## 1. Project Overview

The ESP32 Multitasking Sensor Hub is a FreeRTOS-based IoT project developed using an ESP32 and MPU6050 sensor in the Wokwi simulator.

The system performs multiple operations simultaneously, including sensor data acquisition, MQTT communication, local data logging, LED indication and button event handling.

In Week 4, the project was extended with Task Watchdog Timer (TWDT) implementation, simulated task failure detection, automatic recovery, stack usage monitoring and stack memory optimization.

A one-hour continuous simulation test was also performed to evaluate system stability.

## 2. Project Objectives

- Implement the ESP32 Task Watchdog Timer.
- Detect and recover from simulated task hangs.
- Monitor individual task stack usage using FreeRTOS high-water marks.
- Optimize stack allocation based on measured usage.
- Perform a one-hour continuous stability test.
- Monitor sensor errors, queue overflows and MQTT publishing performance.

## 3. Hardware and Software Requirements

### Hardware Components

All components were simulated using Wokwi.

- ESP32 DevKit V4
- MPU6050 accelerometer and gyroscope
- LED
- 220Ω resistor
- Push button

### Software and Technologies

- Arduino Framework
- ESP32 / ESP-IDF
- FreeRTOS
- Wokwi Simulator
- LittleFS
- PubSubClient MQTT Library
- HiveMQ Public MQTT Broker

## 4. Hardware Connections

| Component | ESP32 Pin |
|---|---|
| MPU6050 SDA | GPIO 21 |
| MPU6050 SCL | GPIO 22 |
| LED | GPIO 2 |
| Push Button | GPIO 18 |
| MPU6050 I2C Address | 0x68 |

The MPU6050 communicates with the ESP32 through the I2C interface.

The push button is connected to GPIO18 and uses an interrupt-based event detection mechanism.

## 5. FreeRTOS System Architecture

The system consists of six independent FreeRTOS application tasks. Each task has a dedicated responsibility and priority.

| Task | Priority | Stack Allocation | Function |
|---|---:|---:|---|
| SensorAcquisition | 4 | 2560 B | Reads accelerometer, gyroscope and temperature data |
| MQTTPublisher | 3 | 4608 B | Publishes sensor telemetry through MQTT |
| ButtonEvent | 3 | 2560 B | Handles button events using an interrupt and semaphore |
| LittleFSLogger | 2 | 4096 B | Stores sensor readings in LittleFS |
| SerialReporter | 2 | 2560 B | Reports sensor data and system statistics |
| LEDHeartbeat | 1 | 2560 B | Blinks the LED to indicate system activity |

The tasks communicate using FreeRTOS queues and synchronization mechanisms.

## 6. Task Watchdog Timer Implementation

The ESP32 Task Watchdog Timer (TWDT) is configured to monitor the execution of all six application tasks.

### Watchdog Configuration

| Parameter | Configuration |
|---|---|
| Watchdog timeout | 15 seconds |
| Panic on timeout | Enabled |
| Monitored application tasks | 6 |
| Watchdog feeding | Periodic |
| Recovery mechanism | ESP32 restart |

Each application task subscribes to the watchdog and periodically resets it during normal operation.

If a task stops executing and fails to reset its watchdog timer, the watchdog detects the failure and triggers the configured panic and restart mechanism.

### Simulated Task Hang Test

A controlled task hang was introduced to verify watchdog functionality.

The GPIO18 push button was used to trigger the test. The button event was detected through an interrupt and binary semaphore.

The SensorAcquisition task was then intentionally stopped from feeding its watchdog timer.

The watchdog detected the unresponsive task and triggered an automatic ESP32 restart.

After reboot, the application initialized its tasks again and resumed normal sensor acquisition and MQTT communication.

**Test result:** Watchdog detection and automatic restart successfully demonstrated.

## 7. Stack High-Water Mark Monitoring

Task stack usage was measured using the FreeRTOS function:

`uxTaskGetStackHighWaterMark()`

The high-water mark represents the minimum amount of unused stack space recorded since a task started.

Three parameters are reported:

- **Allocated Stack:** Total stack memory assigned to a task.
- **Minimum Free Stack:** Lowest recorded unused stack memory.
- **Peak Used Stack:** Maximum observed stack consumption, calculated by subtracting minimum free stack from allocated stack.

### Final Stack Measurements

| Task | Allocated | Minimum Free | Peak Used |
|---|---:|---:|---:|
| SensorAcquisition | 2560 B | 1084 B | 1476 B |
| LEDHeartbeat | 2560 B | 1096 B | 1464 B |
| SerialReporter | 2560 B | 1060 B | 1500 B |
| ButtonEvent | 2560 B | 1136 B | 1424 B |
| LittleFSLogger | 4096 B | 948 B | 3148 B |
| MQTTPublisher | 4608 B | 1588 B | 3020 B |

The LittleFSLogger task showed the highest stack consumption. Its allocation was retained at 4096 bytes to maintain additional stack capacity.

## 8. Stack Memory Optimization

Initial stack measurements were used to identify unnecessary stack allocation in the application tasks.

Based on the measured usage, the stack allocations were revised while retaining additional free stack capacity.

| Parameter | Original | Optimized |
|---|---:|---:|
| SensorAcquisition | 4096 B | 2560 B |
| LEDHeartbeat | 3072 B | 2560 B |
| SerialReporter | 4096 B | 2560 B |
| ButtonEvent | 3072 B | 2560 B |
| LittleFSLogger | 4096 B | 4096 B |
| MQTTPublisher | 6144 B | 4608 B |
| **Total** | **24576 B** | **18944 B** |

### Optimization Results

- Original allocated stack: 24,576 bytes.
- Optimized allocated stack: 18,944 bytes.
- Total memory saved: 5,632 bytes.
- Reduction in allocated task stack: approximately 22.9%.

The optimized configuration was tested to verify that all six tasks continued operating normally.

## 9. Storage and MQTT Connectivity

### LittleFS Storage

LittleFS is used for local sensor data logging.

The LittleFSLogger task receives sensor records through a FreeRTOS queue and stores them in a CSV file.

File rotation is implemented to prevent the active log file from growing indefinitely.

### MQTT Communication

Sensor readings are transmitted through the HiveMQ public MQTT broker.

| Parameter | Configuration |
|---|---|
| Broker | broker.hivemq.com |
| Port | 1883 |
| Protocol | MQTT |
| Topic | `wokwi/sensorhub/week3/esp32-7f3a/telemetry` |
| Wi-Fi SSID | Wokwi-GUEST |

The MQTTPublisher task handles message transmission and connection management.

The MQTT messages contain sensor sequence numbers, uptime, accelerometer values, gyroscope values and temperature.

## 10. One-Hour Continuous Stability Test

A one-hour continuous simulation test was performed using the optimized stack configuration.

The objective was to evaluate long-running sensor acquisition, FreeRTOS task execution, MQTT publishing, local logging and stack stability.

### Observed Results

| Parameter | Result |
|---|---:|
| Test duration | Approximately 1 hour |
| Sensor sequence | Approximately 18,000 |
| MQTT published messages | Approximately 18,000 |
| Sensor sampling interval | 200 ms |
| Serial reporting interval | 1000 ms |
| LED heartbeat interval | 500 ms |
| Watchdog subscriptions | 6/6 |
| MQTT queue overflows | 0 |
| Logger queue overflows | 0 |
| Sensor read errors | 0 |

### Storage and Stack Observations

- LittleFS records written: approximately 18,009.
- LittleFS used storage in the final reported snapshot: 49,152 bytes.
- Minimum free stack across the six tasks: 948 bytes.
- No unexpected watchdog restart or task failure was observed in the supplied final test logs.

Dedicated Wi-Fi and MQTT reconnection totals and free heap measurements were not collected in this test.

## 11. Final Results and Conclusion

The Week 4 implementation successfully demonstrated the use of the ESP32 Task Watchdog Timer for application task monitoring and recovery from a simulated task hang.

FreeRTOS high-water mark measurements provided information about the stack requirements of all six application tasks. These measurements were used to optimize the total allocated task stack memory by approximately 22.9%.

The optimized configuration maintained normal operation during the one-hour continuous simulation test.

The final observed results showed:

- Successful watchdog monitoring of all six application tasks.
- Successful detection of a simulated task hang.
- Automatic ESP32 restart and recovery.
- Reduced task stack allocation.
- Continuous MQTT sensor telemetry.
- Local LittleFS data logging.
- Zero reported sensor read errors.
- Zero reported MQTT and logger queue overflows.

This project provided practical experience with ESP32 development, FreeRTOS multitasking, task scheduling, watchdog mechanisms, memory optimization, local storage and MQTT-based IoT communication.

## 12. Project Links

- **Wokwi Simulation:** [Add your Wokwi project link]
- **GitHub Repository:** [Add your GitHub repository link]
- **Project Demonstration Video:** [Watch the Project Demonstration](https://drive.google.com/file/d/103ddRm8cC63hNUVNKwcOuo-Y2cHg2md1/view?usp=drive_link)

## 13. Future Improvements

- Add dedicated Wi-Fi and MQTT reconnection counters.
- Monitor free heap memory during long-running operation.
- Implement more detailed system fault logging.
- Add configurable sensor sampling intervals.
- Extend testing to longer continuous operating periods.

---

**Project:** ESP32 Multitasking Sensor Hub  
**Development Environment:** Wokwi Simulator  
**Framework:** Arduino with FreeRTOS  
**Project Phase:** Week 4 – Watchdog and Stack Optimization
