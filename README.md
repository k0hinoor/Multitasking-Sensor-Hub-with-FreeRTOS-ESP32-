# ESP32 Multitasking Sensor Hub — Week 2 Synchronization

![ESP32](https://img.shields.io/badge/MCU-ESP32-blue) ![FreeRTOS](https://img.shields.io/badge/RTOS-FreeRTOS-green) ![Wokwi](https://img.shields.io/badge/Simulator-Wokwi-orange) ![Language](https://img.shields.io/badge/Language-C%2B%2B-informational)

A hands-on embedded-systems project built with an **ESP32 DevKit V1**, **FreeRTOS**, and an **MPU6050** sensor. The firmware is developed and tested in the **Wokwi simulator** using the Arduino-ESP32 framework.

Week 1 established periodic tasks and timestamp-based timing measurements. In Week 2, the project adds synchronization: queue-based data transfer, mutex protection for shared Serial output, and a GPIO interrupt that signals a task through a binary semaphore.

## Project overview

![Wokwi base circuit: ESP32, MPU6050 and LED](assets/wokwi-base-circuit.png)

The simulation uses an MPU6050 to provide accelerometer, gyroscope, and temperature data. A red LED provides a visual heartbeat, and a pushbutton connected to GPIO18 generates an interrupt-driven event.

## What this project demonstrates

- FreeRTOS tasks with different priorities and periodic execution.
- MPU6050 data acquisition over I²C.
- Queue-based transfer of the latest sensor sample and LED timing data.
- A mutex protecting multi-part writes to the shared Serial output.
- A GPIO18 falling-edge interrupt that gives a binary semaphore to a waiting task.
- Timestamp-based measurement of task execution periods.
- A controlled comparison of Serial output with and without a mutex.

> **Task count:** The firmware creates four application tasks: `SensorRead`, `SerialReport`, `ButtonEvent`, and `LEDHeartbeat`. The Arduino-ESP32 framework also runs its internal `loopTask`; it is not counted as one of these application tasks.

## Hardware and Wokwi connections

| Component | Connection | ESP32 pin |
|---|---|---|
| MPU6050 | VCC | 3V3 |
| MPU6050 | GND | GND |
| MPU6050 | SDA | GPIO21 |
| MPU6050 | SCL | GPIO22 |
| Red LED | Anode through 220 Ω resistor | GPIO2 |
| Red LED | Cathode | GND |
| Pushbutton | One contact group | GPIO18 |
| Pushbutton | Opposite contact group | GND |

- MPU6050 I²C address: `0x68`
- I²C clock: `100 kHz`
- Button input mode: `INPUT_PULLUP`
- Button active state: LOW; interrupt trigger: `FALLING`

The Wokwi tactile pushbutton has four terminals arranged as two internally connected contact groups. Connect GPIO18 to one group and GND to the opposite group.

![Wokwi four-terminal pushbutton component](assets/wokwi-pushbutton-component.png)

## FreeRTOS task architecture

| Task | Priority | Timing | Responsibility |
|---|---:|---|---|
| `SensorRead` | 3 (highest) | Every 200 ms | Reads the MPU6050 and updates `sensorQueue`. |
| `SerialReport` | 2 | Every 1000 ms | Receives the latest sensor and LED timing data and prints the report. |
| `ButtonEvent` | 2 | Event-driven | Waits for the binary semaphore and reports a button event. |
| `LEDHeartbeat` | 1 (lowest) | Every 500 ms | Toggles GPIO2 and updates `ledTimingQueue`. |

Larger numerical values represent higher FreeRTOS task priorities. `ButtonEvent` remains blocked while it has no button event to process.

```mermaid
flowchart TB
    ESP[ESP32 DevKit V1] --> SCH[FreeRTOS scheduler]
    SCH --> S[SensorRead<br/>Priority 3<br/>200 ms]
    SCH --> R[SerialReport<br/>Priority 2<br/>1000 ms]
    SCH --> B[ButtonEvent<br/>Priority 2<br/>Event-driven]
    SCH --> L[LEDHeartbeat<br/>Priority 1<br/>500 ms]

    MPU[MPU6050] -->|I2C: GPIO21 SDA / GPIO22 SCL| S
    S -->|xQueueOverwrite| SQ[(sensorQueue)]
    SQ -->|xQueueReceive| R

    L --> LED[LED on GPIO2]
    L -->|xQueueOverwrite| LQ[(ledTimingQueue)]
    LQ -->|xQueueReceive| R

    BTN[Pushbutton on GPIO18] --> ISR[GPIO falling-edge ISR]
    ISR -->|xSemaphoreGiveFromISR| SEM[(Binary semaphore)]
    SEM -->|xSemaphoreTake| B

    R -->|takes and gives| M[[Serial mutex]]
    B -->|takes and gives| M
    M --> MON[Serial Monitor]
```

## Synchronization primitives

### 1. Queue — passing sensor data between tasks

`SensorRead` reads the MPU6050 and writes a `SensorData` structure to `sensorQueue`. `SerialReport` receives the latest sample using `xQueueReceive()`.

The sensor queue has a length of one and uses `xQueueOverwrite()`. This deliberately retains the newest reading rather than accumulating older samples while the reporter runs at a slower rate. A second one-item queue, `ledTimingQueue`, passes the latest LED timing information to the reporter.

### 2. Mutex — protecting shared Serial output

Both `SerialReport` and `ButtonEvent` write multi-line messages to the same Serial output. The `serialMutex` ensures that only one task writes its complete message block at a time.

The tasks acquire the mutex with `xSemaphoreTake()` and release it with `xSemaphoreGive()`. The mutex is never taken inside the interrupt service routine. Only the sensor task accesses `Wire` during normal runtime, so this version protects Serial rather than the I²C bus.

### 3. Binary semaphore — notifying a task from an interrupt

The pushbutton is connected to GPIO18, configured as `INPUT_PULLUP`, and attached to a falling-edge interrupt with `attachInterrupt()`.

The ISR calls `xSemaphoreGiveFromISR()` to signal `buttonSemaphore`. The `ButtonEvent` task waits with `xSemaphoreTake(buttonSemaphore, portMAX_DELAY)` and wakes when the semaphore is given.

The ISR does not print to Serial, take a mutex, or perform blocking work. It only signals the semaphore and requests a context switch if a higher-priority task was woken.

A binary semaphore stores at most one pending signal. Very rapid presses may be coalesced if the task has not consumed the previous signal. The Wokwi button is configured with bounce disabled; a physical button would need debouncing.

## Timing measurements

Task start timestamps are measured with `esp_timer_get_time()`, which returns elapsed time in microseconds. Each periodic task calculates its observed period by subtracting its previous start timestamp from its current one.

| Task | Target period | Observed period |
|---|---:|---:|
| Sensor acquisition | 200 ms | 200.00 ms |
| LED heartbeat | 500 ms | 499.97 ms |
| Serial reporting | 1000 ms | 1000.00 ms |
| Button event | Event-driven | Not periodic |

These are observed Wokwi simulation values, not a physical-hardware benchmark or a guarantee of hard real-time timing.

## Wokwi test evidence

### MPU6050 sensor readings

Configured Wokwi values: acceleration X/Y/Z = `0.50 / -0.25 / 0.85 g`, gyroscope X/Y/Z = `10 / 20 / 45 dps`, and temperature = `26 °C`.

![MPU6050 sensor readings](assets/mpu6050-sensor-readings.png)

### Button interrupt and binary semaphore

Pressing the EVENT button triggers the GPIO18 interrupt. The ISR gives the binary semaphore, and the waiting `ButtonEvent` task prints the event message.

![Button interrupt and semaphore output](assets/button-interrupt-semaphore.png)

### Mutex experiment: without protection

For the comparison, the firmware was run with the Serial mutex disabled and short demonstration gaps enabled. The captured output shows button-task text appearing in the middle of the Serial report, demonstrating interleaved writes to a shared output stream.

![Serial output with mutex disabled](assets/mutex-disabled-interleaving.png)

### Mutex experiment: with protection

With the mutex enabled, the reporting task keeps its multi-line output together. The button task waits until the reporting task releases the mutex before writing its event message.

![Serial output with mutex enabled](assets/mutex-enabled-protected-output.png)

## Normal operating configuration

For the final, normal-running firmware, use:

```cpp
#define USE_SERIAL_MUTEX 1
#define SERIAL_INTERLEAVING_DEMO 0
```

The mutex remains enabled. The artificial delays are disabled. During the mutex comparison only, `SERIAL_INTERLEAVING_DEMO` is enabled to create an observable opportunity for task output to interleave when the mutex is disabled.

The experiment intentionally holds the mutex across short delays so the waiting behaviour is visible. This is demonstration-only. Production firmware should keep mutex hold times short and should not deliberately delay while holding a mutex.

## How to run the project

1. Open the Wokwi ESP32 project.
2. Keep `sketch.ino` and `diagram.json` in the same project.
3. Check the MPU6050 connections on GPIO21/GPIO22, LED on GPIO2, and pushbutton on GPIO18/GND.
4. Open the Serial Monitor at `115200` baud.
5. Start the simulation and confirm that sensor reports and timing values appear.
6. Press the EVENT button and confirm that the button event is reported.
7. For the mutex comparison, enable the demonstration gaps and compare the output with `USE_SERIAL_MUTEX` set to `0` and `1`.
8. Restore the normal operating configuration shown above after the experiment.

## Key APIs used

| API | Purpose |
|---|---|
| `xTaskCreate()` | Creates an application task. |
| `vTaskDelayUntil()` | Maintains periodic task execution. |
| `xQueueCreate()` | Creates a queue. |
| `xQueueOverwrite()` | Replaces the item in a one-item queue with the latest data. |
| `xQueueReceive()` | Receives data from a queue. |
| `xSemaphoreCreateMutex()` | Creates the Serial mutex. |
| `xSemaphoreTake()` / `xSemaphoreGive()` | Acquires and releases the mutex or takes the semaphore. |
| `xSemaphoreCreateBinary()` | Creates the button's binary semaphore. |
| `xSemaphoreGiveFromISR()` | Signals the semaphore from the GPIO ISR. |
| `attachInterrupt()` | Attaches the GPIO18 falling-edge interrupt. |
| `esp_timer_get_time()` | Reads elapsed time in microseconds. |

## Limitations and next steps

- The project has been tested in Wokwi; physical ESP32 behaviour and timing still need hardware validation.
- The Wokwi button has bounce disabled. A physical button needs debouncing.
- A binary semaphore can coalesce rapid presses. A counting semaphore or queue would be more appropriate if every rapid press must be retained.
- The current runtime has one I²C reader task. If more tasks access the I²C bus later, protect shared bus access with a mutex.
- The mutex comparison uses artificial delays for visibility; those delays are disabled in normal operation.

Possible next improvements include stack high-water-mark monitoring, CPU utilisation measurement, watchdog supervision, flash logging, MQTT publishing, and a priority-inversion demonstration.

## Conclusion

Week 2 extends the original periodic sensor hub with synchronization between FreeRTOS tasks. The Wokwi tests demonstrate queue-based data transfer, mutex protection of shared Serial output, and interrupt-to-task notification using a binary semaphore. The comparison with and without the mutex makes the effect of unsynchronized shared-resource access visible in the captured Serial output.
