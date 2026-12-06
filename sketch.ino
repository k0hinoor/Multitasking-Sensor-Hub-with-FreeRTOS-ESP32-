
#include <Arduino.h>
#include <Wire.h>
#include <esp_timer.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

// =================================================
// 1. HARDWARE CONFIGURATION
// =================================================

#define LED_PIN       2
#define MPU_SDA       21
#define MPU_SCL       22
#define MPU_ADDRESS   0x68

#define WHO_AM_I_REG  0x75
#define PWR_MGMT_1    0x6B
#define ACCEL_CONFIG  0x1C
#define GYRO_CONFIG   0x1B
#define ACCEL_XOUT_H  0x3B

// Task periods
#define SENSOR_PERIOD_MS  200
#define LED_PERIOD_MS     500
#define SERIAL_PERIOD_MS  1000

// Task priorities
#define SENSOR_PRIORITY   3
#define SERIAL_PRIORITY   2
#define LED_PRIORITY      1

// =================================================
// 2. DATA STRUCTURES
// =================================================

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

// =================================================
// 3. GLOBAL OBJECTS
// =================================================

QueueHandle_t sensorQueue;
QueueHandle_t ledTimingQueue;

bool mpuReady = false;

// =================================================
// 4. MPU6050 REGISTER FUNCTIONS
// =================================================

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

// =================================================
// 5. MPU6050 INITIALIZATION
// =================================================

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

  // Accelerometer: +/- 2g
  if (!writeRegister(ACCEL_CONFIG, 0x00)) {
    return false;
  }

  // Gyroscope: +/- 250 dps
  if (!writeRegister(GYRO_CONFIG, 0x00)) {
    return false;
  }

  vTaskDelay(pdMS_TO_TICKS(100));

  return true;
}

// =================================================
// 6. SENSOR READING FUNCTION
// =================================================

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

  data->ax = makeSignedValue(raw[0], raw[1]);
  data->ay = makeSignedValue(raw[2], raw[3]);
  data->az = makeSignedValue(raw[4], raw[5]);

  data->temperature =
      makeSignedValue(raw[6], raw[7]);

  data->gx = makeSignedValue(raw[8], raw[9]);
  data->gy = makeSignedValue(raw[10], raw[11]);
  data->gz = makeSignedValue(raw[12], raw[13]);

  return true;
}

// =================================================
// 7. TASK 1: SENSOR ACQUISITION
// Priority: 3
// Period: 200 ms
// =================================================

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

    // Read MPU6050
    sample.valid =
        mpuReady && readMPU6050(&sample);

    // Send latest reading to reporting task.
    // Queue length is 1, so overwrite old data.
    xQueueOverwrite(sensorQueue, &sample);

    // Maintain a fixed sampling period
    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(SENSOR_PERIOD_MS)
    );
  }
}

// =================================================
// 8. TASK 2: LED HEARTBEAT
// Priority: 1
// Period: 500 ms
// =================================================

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

    // Send LED timing to reporting task
    xQueueOverwrite(ledTimingQueue, &timing);

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(LED_PERIOD_MS)
    );
  }
}

// =================================================
// 9. TASK 3: SERIAL REPORTING
// Priority: 2
// Period: 1000 ms
// =================================================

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

    // Get newest sensor sample
    if (xQueueReceive(
          sensorQueue,
          &newSensor,
          0) == pdPASS) {

      latestSensor = newSensor;
    }

    // Get newest LED timing
    if (xQueueReceive(
          ledTimingQueue,
          &newLedTiming,
          0) == pdPASS) {

      latestLedTiming = newLedTiming;
    }

    // ---------------------------------------------
    // TASK TIMING REPORT
    // ---------------------------------------------

    Serial.println();
    Serial.println("================================");
    Serial.println("       WEEK 1 TIMING LOG");
    Serial.println("================================");

    Serial.print("[SENSOR] Timestamp: ");
    Serial.print(latestSensor.timestampUs / 1000.0, 2);

    Serial.print(" ms | Period: ");
    Serial.print(latestSensor.periodUs / 1000.0, 2);

    Serial.println(" ms");

    Serial.print("[LED] Timestamp: ");
    Serial.print(latestLedTiming.timestampUs / 1000.0, 2);

    Serial.print(" ms | Period: ");
    Serial.print(latestLedTiming.periodUs / 1000.0, 2);

    Serial.println(" ms");

    Serial.print("[SERIAL] Timestamp: ");
    Serial.print(startUs / 1000.0, 2);

    Serial.print(" ms | Period: ");
    Serial.print(serialPeriodUs / 1000.0, 2);

    Serial.println(" ms");

    // ---------------------------------------------
    // SENSOR DATA REPORT
    // ---------------------------------------------

    if (latestSensor.valid) {

      float ax = latestSensor.ax / 16384.0f;
      float ay = latestSensor.ay / 16384.0f;
      float az = latestSensor.az / 16384.0f;

      float gx = latestSensor.gx / 131.0f;
      float gy = latestSensor.gy / 131.0f;
      float gz = latestSensor.gz / 131.0f;

      float temp =
          (latestSensor.temperature / 340.0f) + 36.53f;

      Serial.println();
      Serial.println("------ MPU6050 DATA ------");

      Serial.print("Accel X: ");
      Serial.print(ax, 2);

      Serial.print(" g | Y: ");
      Serial.print(ay, 2);

      Serial.print(" g | Z: ");
      Serial.print(az, 2);

      Serial.println(" g");

      Serial.print("Gyro X: ");
      Serial.print(gx, 2);

      Serial.print(" dps | Y: ");
      Serial.print(gy, 2);

      Serial.print(" dps | Z: ");
      Serial.print(gz, 2);

      Serial.println(" dps");

      Serial.print("Temperature: ");
      Serial.print(temp, 2);

      Serial.println(" C");

    } else {

      Serial.println("[ERROR] MPU6050 data unavailable");
    }

    Serial.println("================================");
  }
}

// =================================================
// 10. ARDUINO SETUP
// =================================================

void setup() {

  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);

  digitalWrite(LED_PIN, LOW);

  Serial.println();
  Serial.println("================================");
  Serial.println(" ESP32 FREERTOS SENSOR HUB");
  Serial.println(" WEEK 1 - TASK SCHEDULING");
  Serial.println("================================");

  // Initialize I2C
  Wire.begin(MPU_SDA, MPU_SCL);
  Wire.setClock(100000);

  Serial.println("[BOOT] I2C initialized");

  // Initialize sensor
  mpuReady = initializeMPU6050();

  if (mpuReady) {
    Serial.println("[BOOT] MPU6050 detected: 0x68");
  } else {
    Serial.println("[ERROR] MPU6050 not detected");
  }

  // Create latest-value queues.
  // xQueueOverwrite requires a queue of length 1.
  sensorQueue = xQueueCreate(
    1,
    sizeof(SensorData)
  );

  ledTimingQueue = xQueueCreate(
    1,
    sizeof(TaskTiming)
  );

  if (sensorQueue == NULL ||
      ledTimingQueue == NULL) {

    Serial.println("[FATAL] Queue creation failed");

    while (true) {
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }

  Serial.println("[BOOT] Queues created");

  // -----------------------------------------------
  // CREATE TASK 1: SENSOR ACQUISITION
  // Priority = 3
  // -----------------------------------------------

  BaseType_t sensorResult = xTaskCreate(
    sensorTask,
    "SensorRead",
    4096,
    NULL,
    SENSOR_PRIORITY,
    NULL
  );

  // -----------------------------------------------
  // CREATE TASK 2: LED HEARTBEAT
  // Priority = 1
  // -----------------------------------------------

  BaseType_t ledResult = xTaskCreate(
    ledTask,
    "LEDHeartbeat",
    3072,
    NULL,
    LED_PRIORITY,
    NULL
  );

  // -----------------------------------------------
  // CREATE TASK 3: SERIAL REPORTING
  // Priority = 2
  // -----------------------------------------------

  BaseType_t serialResult = xTaskCreate(
    serialReportTask,
    "SerialReport",
    4096,
    NULL,
    SERIAL_PRIORITY,
    NULL
  );

  // Print task creation status
  Serial.println();

  Serial.print("[CREATE] Sensor Task: ");
  Serial.println(sensorResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("[CREATE] LED Task: ");
  Serial.println(ledResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("[CREATE] Serial Task: ");
  Serial.println(serialResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.println();
  Serial.println("[BOOT] Three application tasks configured");
  Serial.println("[BOOT] Starting periodic execution...");
}

// =================================================
// 11. REQUIRED ARDUINO LOOP
// =================================================

void loop() {

  // No application work is performed here.
  // The three custom FreeRTOS tasks do the work.

  vTaskDelay(pdMS_TO_TICKS(1000));
}
