

# Multitasking Sensor Hub with FreeRTOS (ESP32)

## 1. Project Overview

The Multitasking Sensor Hub is an embedded systems project developed using an ESP32 microcontroller and FreeRTOS.

The project demonstrates real-time multitasking by executing three independent application tasks with different priorities.

An MPU6050 sensor is used to collect accelerometer, gyroscope, and temperature readings. Sensor data is transferred between tasks using FreeRTOS queues.

The system also demonstrates periodic task scheduling, LED heartbeat control, serial reporting, and timestamp-based execution-period measurements.

**Platform:** ESP32 DevKit V1  
**Development Framework:** Arduino-ESP32  
**RTOS:** FreeRTOS  
**Simulation Environment:** Wokwi  
**Programming Language:** C++

---

## 2. Project Objectives

- Implement three concurrent FreeRTOS application tasks.
- Understand task scheduling and priority-based execution.
- Read sensor data from the MPU6050 using I2C communication.
- Implement queue-based communication between tasks.
- Generate a periodic LED heartbeat.
- Use `vTaskDelayUntil()` for periodic task execution.
- Measure task execution periods using timestamps.
- Analyse scheduling behaviour through serial output.

---

## 3. Hardware Components

| Component | Purpose |
|---|---|
| ESP32 DevKit V1 | Main microcontroller |
| MPU6050 | Accelerometer and gyroscope |
| Red LED | Visual heartbeat indicator |
| 220Ω resistor | LED current limiting |

All components are simulated using Wokwi.

---

## 4. Pin Configuration

| Component Pin | ESP32 Pin |
|---|---|
| MPU6050 VCC | 3V3 |
| MPU6050 GND | GND |
| MPU6050 SDA | GPIO21 |
| MPU6050 SCL | GPIO22 |
| LED Anode | GPIO2 through 220Ω resistor |
| LED Cathode | GND |

**MPU6050 I2C Address:** `0x68`

**I2C Communication Speed:** 100 kHz

---

## 5. FreeRTOS Task Architecture

The firmware consists of three explicitly created application tasks.

### Task 1: Sensor Acquisition

- **Task Name:** SensorRead
- **Priority:** 3 (Highest)
- **Target Period:** 200 ms
- Reads accelerometer, gyroscope, and temperature data.
- Communicates with the MPU6050 through I2C.
- Records execution timestamps.
- Transfers the latest sensor sample to a FreeRTOS queue.

### Task 2: LED Heartbeat

- **Task Name:** LEDHeartbeat
- **Priority:** 1 (Lowest)
- **Target Period:** 500 ms
- Toggles the LED connected to GPIO2.
- Records execution timestamps.
- Transfers timing information through a FreeRTOS queue.

### Task 3: Serial Reporting

- **Task Name:** SerialReport
- **Priority:** 2 (Medium)
- **Target Period:** 1000 ms
- Receives the latest sensor data and LED timing information.
- Converts raw sensor readings into physical units.
- Displays sensor values and task timing measurements through the Serial Monitor.

**Priority convention:** A higher numerical priority represents a higher scheduling priority in FreeRTOS.

The Arduino framework also maintains its internal `loopTask`; it is not counted among the three application tasks implemented for this assignment.

---

## 6. Task Architecture Diagram

```text
                  ESP32 DEVKIT V1
                         |
                  FreeRTOS Scheduler
                         |
          +--------------+--------------+
          |              |              |
          v              v              v
      SENSOR TASK     LED TASK     SERIAL TASK
      Priority 3      Priority 1   Priority 2
      200 ms          500 ms       1000 ms
          |              |              ^
          v              v              |
       MPU6050         GPIO2 LED         |
          |              |              |
          v              v              |
     SENSOR QUEUE   LED TIMING QUEUE ---+
          |                             |
          +-----------------------------+
                         |
                         v
                   SERIAL MONITOR
```

### Data Flow

1. The Sensor Acquisition Task reads data from the MPU6050 and updates the Sensor Queue.
2. The LED Heartbeat Task toggles the LED and updates the LED Timing Queue.
3. The Serial Reporting Task receives the latest information from both queues.
4. Sensor values and timing measurements are displayed in the Serial Monitor.

Both queues have a capacity of one item. The `xQueueOverwrite()` function keeps the latest available data rather than accumulating an outdated backlog.

---

## 7. Scheduling and Timing

The project uses FreeRTOS periodic scheduling to control the execution of all three application tasks.

### FreeRTOS Functions Used

| Function | Purpose |
|---|---|
| `xTaskCreate()` | Creates individual application tasks |
| `vTaskDelayUntil()` | Maintains periodic task execution |
| `xQueueCreate()` | Creates communication queues |
| `xQueueOverwrite()` | Updates a single-item queue with the latest data |
| `xQueueReceive()` | Retrieves data from a queue |

### Timestamp Measurement

Task execution timestamps are measured using:

```cpp
esp_timer_get_time()
```

This function returns elapsed time in microseconds.

The difference between consecutive task-start timestamps is calculated to determine the actual execution period.

**Period calculation:**

```text
Actual Period = Current Timestamp - Previous Timestamp
```

The calculated period is converted from microseconds into milliseconds for display.

### Configured Scheduling Periods

| Task | Priority | Target Period |
|---|---:|---:|
| Sensor Acquisition | 3 | 200 ms |
| Serial Reporting | 2 | 1000 ms |
| LED Heartbeat | 1 | 500 ms |

---

## 8. Simulation Results

The project was implemented and tested using the Wokwi ESP32 simulator.

### 8.1 MPU6050 Sensor Readings

The following values were configured in the Wokwi MPU6050 simulation.

| Parameter | Configured Value |
|---|---:|
| Acceleration X | 0.50 g |
| Acceleration Y | -0.25 g |
| Acceleration Z | 0.85 g |
| Gyroscope X | 10 dps |
| Gyroscope Y | 20 dps |
| Gyroscope Z | 45 dps |
| Temperature | 26°C |

The Serial Monitor successfully displayed the configured sensor values.

### 8.2 Measured Task Periods

The following measurements were obtained from the Wokwi Serial Monitor.

| Task | Target Period | Observed Period |
|---|---:|---:|
| Sensor Acquisition | 200 ms | 200.00 ms |
| LED Heartbeat | 500 ms | 499.97 ms |
| Serial Reporting | 1000 ms | 1000.00 ms |

The initial LED measurement was approximately 499.48 ms, followed by approximately 499.97 ms in subsequent measurements.

### 8.3 Sample Timing Log

The following excerpt is taken from the actual simulation output:

```text
[SENSOR] Timestamp: 2438.85 ms | Period: 200.00 ms
[LED] Timestamp: 2139.85 ms | Period: 499.97 ms
[SERIAL] Timestamp: 2639.85 ms | Period: 1000.00 ms
```

The sensor and LED timestamps represent their latest recorded execution times available to the Serial Reporting Task. Their period values are calculated independently within their respective tasks.

The first serial reporting period is displayed as 0 ms because no previous reporting timestamp exists.

These measurements demonstrate periodic execution close to the configured scheduling intervals in the Wokwi simulation.

**Note:** The observed timing values represent simulation results and should not be interpreted as a physical hardware performance benchmark or a guarantee of hard real-time behaviour.

---

## 9. Key Concepts Demonstrated

- Real-Time Operating Systems (RTOS)
- FreeRTOS task creation and management
- Priority-based task scheduling
- Concurrent task execution
- Periodic task scheduling
- I2C sensor communication
- Inter-task communication using queues
- Timestamp-based timing measurements
- Embedded firmware development

---

## 10. Conclusion

The Multitasking Sensor Hub successfully demonstrates FreeRTOS-based multitasking on an ESP32 microcontroller.

Three application tasks independently perform sensor acquisition, LED heartbeat control, and serial reporting.

The MPU6050 provides simulated sensor data through I2C communication, while FreeRTOS queues enable data exchange between the application tasks.

Timestamp-based measurements show that the observed task execution periods closely match their configured scheduling intervals.

The project provides practical experience with task creation, scheduling priorities, periodic execution, and inter-task communication, establishing a foundation for more advanced embedded firmware development.

---

## 11. Future Improvements

- Monitor task stack usage using stack high-water marks.
- Measure CPU utilization.
- Demonstrate priority inversion and mutex-based correction.
- Implement watchdog monitoring.
- Add flash-based sensor data logging.
- Publish sensor readings using MQTT.
- Explore additional RTOS synchronization mechanisms.

