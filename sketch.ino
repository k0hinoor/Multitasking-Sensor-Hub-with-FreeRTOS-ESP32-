
#include <Arduino.h>
#include <Wire.h>
#include <esp_timer.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

// ==================================================
// 1. HARDWARE CONFIGURATION
// ==================================================

#define LED_PIN       2
#define BUTTON_PIN    18

#define MPU_SDA       21
#define MPU_SCL       22
#define MPU_ADDRESS   0x68

// MPU6050 registers
#define WHO_AM_I_REG  0x75
#define PWR_MGMT_1    0x6B
#define ACCEL_CONFIG  0x1C
#define GYRO_CONFIG   0x1B
#define ACCEL_XOUT_H  0x3B

// Task priorities
#define SENSOR_PRIORITY   3
#define SERIAL_PRIORITY   2
#define BUTTON_PRIORITY   2
#define LED_PRIORITY      1

// Task periods
#define SENSOR_PERIOD_MS  200
#define SERIAL_PERIOD_MS  1000
#define LED_PERIOD_MS     500

// ==================================================
// 2. OPERATING CONFIGURATION
// ==================================================

// Serial mutex protection enabled
#define USE_SERIAL_MUTEX 1

// Experimental delays disabled
#define SERIAL_INTERLEAVING_DEMO 0

#define DEMO_GAP_MS 50

// ==================================================
// 3. DATA STRUCTURES
// ==================================================

struct SensorData {

  bool valid;

  int16_t ax;
  int16_t ay;
  int16_t az;

  int16_t temperature;

  int16_t gx;
  int16_t gy;
  int16_t gz;

  uint64_t timestampUs;
  uint64_t periodUs;
};

struct TaskTiming {

  uint64_t timestampUs;
  uint64_t periodUs;
};

// ==================================================
// 4. GLOBAL FREERTOS OBJECTS
// ==================================================

QueueHandle_t sensorQueue;
QueueHandle_t ledTimingQueue;

SemaphoreHandle_t serialMutex;
SemaphoreHandle_t buttonSemaphore;

bool mpuReady = false;

// ==================================================
// 5. DEMONSTRATION DELAY
// ==================================================

void demoGap() {

#if SERIAL_INTERLEAVING_DEMO

  vTaskDelay(pdMS_TO_TICKS(DEMO_GAP_MS));

#endif
}

// ==================================================
// 6. SERIAL MUTEX CONTROL
// ==================================================

bool acquireSerial() {

#if USE_SERIAL_MUTEX

  return xSemaphoreTake(
    serialMutex,
    portMAX_DELAY
  ) == pdTRUE;

#else

  return true;

#endif
}

void releaseSerial() {

#if USE_SERIAL_MUTEX

  xSemaphoreGive(serialMutex);

#endif
}

// ==================================================
// 7. BUTTON INTERRUPT SERVICE ROUTINE
// ==================================================

void IRAM_ATTR buttonISR() {

  BaseType_t higherPriorityTaskWoken = pdFALSE;

  // Give binary semaphore from ISR
  xSemaphoreGiveFromISR(
    buttonSemaphore,
    &higherPriorityTaskWoken
  );

  // Request context switch if required
  if (higherPriorityTaskWoken == pdTRUE) {

    portYIELD_FROM_ISR();
  }
}

// ==================================================
// 8. MPU6050 REGISTER FUNCTIONS
// ==================================================

bool writeRegister(uint8_t reg, uint8_t value) {

  Wire.beginTransmission(MPU_ADDRESS);

  Wire.write(reg);
  Wire.write(value);

  return Wire.endTransmission() == 0;
}

bool readRegister(uint8_t reg, uint8_t &value) {

  Wire.beginTransmission(MPU_ADDRESS);

  Wire.write(reg);

  if (Wire.endTransmission(false) != 0) {
    return false;
  }

  if (Wire.requestFrom(
        (uint8_t)MPU_ADDRESS,
        (uint8_t)1) != 1) {

    return false;
  }

  value = Wire.read();

  return true;
}

int16_t makeSignedValue(uint8_t high, uint8_t low) {

  uint16_t value =
    ((uint16_t)high << 8) | low;

  return (int16_t)value;
}

// ==================================================
// 9. MPU6050 INITIALIZATION
// ==================================================

bool initializeMPU6050() {

  uint8_t deviceID = 0;

  if (!readRegister(WHO_AM_I_REG, deviceID)) {
    return false;
  }

  if (deviceID != 0x68) {
    return false;
  }

  // Wake up sensor
  if (!writeRegister(PWR_MGMT_1, 0x00)) {
    return false;
  }

  // Accelerometer range: +/- 2g
  if (!writeRegister(ACCEL_CONFIG, 0x00)) {
    return false;
  }

  // Gyroscope range: +/- 250 dps
  if (!writeRegister(GYRO_CONFIG, 0x00)) {
    return false;
  }

  vTaskDelay(pdMS_TO_TICKS(100));

  return true;
}

// ==================================================
// 10. MPU6050 SENSOR READING
// ==================================================

bool readMPU6050(SensorData *data) {

  uint8_t raw[14];

  Wire.beginTransmission(MPU_ADDRESS);

  Wire.write(ACCEL_XOUT_H);

  if (Wire.endTransmission(false) != 0) {
    return false;
  }

  if (Wire.requestFrom(
        (uint8_t)MPU_ADDRESS,
        (uint8_t)14) != 14) {

    return false;
  }

  for (int i = 0; i < 14; i++) {

    if (!Wire.available()) {
      return false;
    }

    raw[i] = Wire.read();
  }

  // Accelerometer
  data->ax = makeSignedValue(raw[0], raw[1]);
  data->ay = makeSignedValue(raw[2], raw[3]);
  data->az = makeSignedValue(raw[4], raw[5]);

  // Temperature
  data->temperature =
    makeSignedValue(raw[6], raw[7]);

  // Gyroscope
  data->gx = makeSignedValue(raw[8], raw[9]);
  data->gy = makeSignedValue(raw[10], raw[11]);
  data->gz = makeSignedValue(raw[12], raw[13]);

  return true;
}

// ==================================================
// 11. TASK 1: SENSOR ACQUISITION
// Priority: 3
// Period: 200 ms
// ==================================================

void sensorTask(void *parameter) {

  SensorData sample = {};

  TickType_t lastWakeTime = xTaskGetTickCount();

  uint64_t previousStartUs = 0;

  while (true) {

    uint64_t startUs = esp_timer_get_time();

    sample.timestampUs = startUs;

    sample.periodUs =
      (previousStartUs == 0)
      ? 0
      : startUs - previousStartUs;

    previousStartUs = startUs;

    // Read sensor
    sample.valid =
      mpuReady && readMPU6050(&sample);

    // Send latest sensor reading
    xQueueOverwrite(
      sensorQueue,
      &sample
    );

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(SENSOR_PERIOD_MS)
    );
  }
}

// ==================================================
// 12. TASK 2: LED HEARTBEAT
// Priority: 1
// Period: 500 ms
// ==================================================

void ledTask(void *parameter) {

  bool ledState = false;

  TickType_t lastWakeTime = xTaskGetTickCount();

  uint64_t previousStartUs = 0;

  TaskTiming timing = {};

  while (true) {

    uint64_t startUs = esp_timer_get_time();

    timing.timestampUs = startUs;

    timing.periodUs =
      (previousStartUs == 0)
      ? 0
      : startUs - previousStartUs;

    previousStartUs = startUs;

    // Toggle LED
    ledState = !ledState;

    digitalWrite(LED_PIN, ledState);

    // Transfer LED timing
    xQueueOverwrite(
      ledTimingQueue,
      &timing
    );

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(LED_PERIOD_MS)
    );
  }
}

// ==================================================
// 13. TASK 3: SERIAL REPORTING
// Priority: 2
// Period: 1000 ms
// ==================================================

void serialReportTask(void *parameter) {

  TickType_t lastWakeTime = xTaskGetTickCount();

  uint64_t previousStartUs = 0;

  SensorData latestSensor = {};
  TaskTiming latestLedTiming = {};

  SensorData newSensor = {};
  TaskTiming newLedTiming = {};

  while (true) {

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(SERIAL_PERIOD_MS)
    );

    uint64_t startUs = esp_timer_get_time();

    uint64_t serialPeriodUs =
      (previousStartUs == 0)
      ? 0
      : startUs - previousStartUs;

    previousStartUs = startUs;

    // Receive latest sensor data
    if (xQueueReceive(
          sensorQueue,
          &newSensor,
          0) == pdPASS) {

      latestSensor = newSensor;
    }

    // Receive latest LED timing
    if (xQueueReceive(
          ledTimingQueue,
          &newLedTiming,
          0) == pdPASS) {

      latestLedTiming = newLedTiming;
    }

    // Acquire Serial mutex
    if (acquireSerial()) {

      Serial.println();
      Serial.println("========== SERIAL REPORT BEGIN ==========");

      demoGap();

      // Sensor timing
      Serial.print("[SENSOR] Timestamp: ");
      Serial.print(latestSensor.timestampUs / 1000.0, 2);
      Serial.print(" ms | Period: ");
      Serial.print(latestSensor.periodUs / 1000.0, 2);
      Serial.println(" ms");

      demoGap();

      // LED timing
      Serial.print("[LED] Timestamp: ");
      Serial.print(latestLedTiming.timestampUs / 1000.0, 2);
      Serial.print(" ms | Period: ");
      Serial.print(latestLedTiming.periodUs / 1000.0, 2);
      Serial.println(" ms");

      demoGap();

      // Serial reporting timing
      Serial.print("[SERIAL] Timestamp: ");
      Serial.print(startUs / 1000.0, 2);
      Serial.print(" ms | Period: ");
      Serial.print(serialPeriodUs / 1000.0, 2);
      Serial.println(" ms");

      demoGap();

      // Sensor data
      if (latestSensor.valid) {

        float ax = latestSensor.ax / 16384.0f;
        float ay = latestSensor.ay / 16384.0f;
        float az = latestSensor.az / 16384.0f;

        float gx = latestSensor.gx / 131.0f;
        float gy = latestSensor.gy / 131.0f;
        float gz = latestSensor.gz / 131.0f;

        float temp =
          (latestSensor.temperature / 340.0f) + 36.53f;

        Serial.println("------ MPU6050 DATA ------");

        demoGap();

        Serial.print("Accel X: ");
        Serial.print(ax, 2);
        Serial.print(" g | Y: ");
        Serial.print(ay, 2);
        Serial.print(" g | Z: ");
        Serial.print(az, 2);
        Serial.println(" g");

        demoGap();

        Serial.print("Gyro X: ");
        Serial.print(gx, 2);
        Serial.print(" dps | Y: ");
        Serial.print(gy, 2);
        Serial.print(" dps | Z: ");
        Serial.print(gz, 2);
        Serial.println(" dps");

        demoGap();

        Serial.print("Temperature: ");
        Serial.print(temp, 2);
        Serial.println(" C");

      } else {

        Serial.println("[ERROR] Sensor data unavailable");
      }

      demoGap();

      Serial.println("========== SERIAL REPORT END ============");

      // Release Serial mutex
      releaseSerial();
    }
  }
}

// ==================================================
// 14. TASK 4: BUTTON EVENT
// Priority: 2
// Event-driven
// ==================================================

void buttonEventTask(void *parameter) {

  while (true) {

    // Wait until ISR gives semaphore
    if (xSemaphoreTake(
          buttonSemaphore,
          portMAX_DELAY) == pdTRUE) {

      // Acquire Serial mutex
      if (acquireSerial()) {

        Serial.println();
        Serial.println("========== BUTTON EVENT BEGIN ==========");

        demoGap();

        Serial.println("[BUTTON] GPIO18 interrupt received");

        demoGap();

        Serial.println("[BUTTON] Binary semaphore received");

        demoGap();

        Serial.println("========== BUTTON EVENT END ============");

        // Release Serial mutex
        releaseSerial();
      }
    }
  }
}

// ==================================================
// 15. ARDUINO SETUP
// ==================================================

void setup() {

  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Configure button
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Serial.println();
  Serial.println("================================");
  Serial.println(" ESP32 FREERTOS SENSOR HUB");
  Serial.println(" WEEK 2 - SYNCHRONIZATION");
  Serial.println("================================");

  // Create Serial mutex
  serialMutex = xSemaphoreCreateMutex();

  // Create binary semaphore
  buttonSemaphore = xSemaphoreCreateBinary();

  // Create sensor queue
  sensorQueue = xQueueCreate(
    1,
    sizeof(SensorData)
  );

  // Create LED timing queue
  ledTimingQueue = xQueueCreate(
    1,
    sizeof(TaskTiming)
  );

  // Check FreeRTOS objects
  if (serialMutex == NULL ||
      buttonSemaphore == NULL ||
      sensorQueue == NULL ||
      ledTimingQueue == NULL) {

    Serial.println("[FATAL] FreeRTOS object creation failed");

    while (true) {
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }

  Serial.println("[BOOT] Serial mutex created");
  Serial.println("[BOOT] Binary semaphore created");
  Serial.println("[BOOT] Queues created");

  // Initialize I2C
  Wire.begin(MPU_SDA, MPU_SCL);
  Wire.setClock(100000);

  Serial.println("[BOOT] I2C initialized");

  // Initialize MPU6050
  mpuReady = initializeMPU6050();

  if (mpuReady) {
    Serial.println("[MPU6050] Detected at 0x68");
  } else {
    Serial.println("[ERROR] MPU6050 not detected");
  }

  // Create Sensor Task
  BaseType_t sensorResult = xTaskCreate(
    sensorTask,
    "SensorRead",
    4096,
    NULL,
    SENSOR_PRIORITY,
    NULL
  );

  // Create LED Task
  BaseType_t ledResult = xTaskCreate(
    ledTask,
    "LEDHeartbeat",
    3072,
    NULL,
    LED_PRIORITY,
    NULL
  );

  // Create Serial Task
  BaseType_t serialResult = xTaskCreate(
    serialReportTask,
    "SerialReport",
    4096,
    NULL,
    SERIAL_PRIORITY,
    NULL
  );

  // Create Button Task
  BaseType_t buttonResult = xTaskCreate(
    buttonEventTask,
    "ButtonEvent",
    3072,
    NULL,
    BUTTON_PRIORITY,
    NULL
  );

  Serial.println();

  Serial.print("[TASK] Sensor: ");
  Serial.println(sensorResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("[TASK] LED: ");
  Serial.println(ledResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("[TASK] Serial: ");
  Serial.println(serialResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("[TASK] Button: ");
  Serial.println(buttonResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.println("[MODE] Serial mutex: ENABLED");
  Serial.println("[MODE] Demonstration delays: DISABLED");

  // Attach interrupt if Button Task exists
  if (buttonResult == pdPASS) {

    attachInterrupt(
      digitalPinToInterrupt(BUTTON_PIN),
      buttonISR,
      FALLING
    );

    Serial.println("[BOOT] GPIO18 interrupt attached");

  } else {

    Serial.println("[ERROR] Button interrupt not attached");
  }

  Serial.println();
  Serial.println("[BOOT] Week 2 initialization complete");
  Serial.println("[BOOT] Press the blue EVENT button");
  Serial.println("================================");
}

// ==================================================
// 16. REQUIRED ARDUINO LOOP
// ==================================================

void loop() {

  // Application tasks handle the project functionality
  vTaskDelay(pdMS_TO_TICKS(1000));
}
