#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <esp_timer.h>
#include "esp_task_wdt.h"
#include "esp_err.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

// =====================================================
// 1. HARDWARE CONFIGURATION
// =====================================================

#define LED_PIN       2
#define BUTTON_PIN    18

#define MPU_SDA       21
#define MPU_SCL       22
#define MPU_ADDRESS   0x68

#define WHO_AM_I_REG  0x75
#define PWR_MGMT_1    0x6B
#define ACCEL_CONFIG  0x1C
#define GYRO_CONFIG   0x1B
#define ACCEL_XOUT_H  0x3B

// =====================================================
// 2. WIFI AND MQTT CONFIGURATION
// =====================================================

#define WIFI_SSID     "Wokwi-GUEST"
#define WIFI_PASSWORD ""

#define MQTT_HOST     "broker.hivemq.com"
#define MQTT_PORT     1883

#define MQTT_TOPIC    "wokwi/sensorhub/week3/esp32-7f3a/telemetry"

// =====================================================
// 3. LITTLEFS CONFIGURATION
// =====================================================

#define LOG_FILE          "/sensor.csv"
#define ARCHIVE_FILE      "/sensor_old.csv"
#define LOG_ROTATE_BYTES  (16 * 1024)

// =====================================================
// 4. TASK CONFIGURATION
// =====================================================

#define SENSOR_PERIOD_MS  200
#define REPORT_PERIOD_MS  1000
#define LED_PERIOD_MS     500

#define SENSOR_PRIORITY   4
#define MQTT_PRIORITY     3
#define BUTTON_PRIORITY   3
#define LOGGER_PRIORITY   2
#define REPORT_PRIORITY   2
#define LED_PRIORITY      1

#define LOGGER_QUEUE_SIZE 32
#define MQTT_QUEUE_SIZE   128

// Optimized stack allocations (bytes)
#define SENSOR_STACK_SIZE  2560
#define LED_STACK_SIZE     2560
#define REPORT_STACK_SIZE  2560
#define BUTTON_STACK_SIZE  2560
#define LOGGER_STACK_SIZE  4096
#define MQTT_STACK_SIZE    4608

// Week 4 watchdog configuration
#define WDT_TIMEOUT_MS     15000
#define WDT_EXPECTED_TASKS 6

// =====================================================
// 5. DATA STRUCTURES
// =====================================================

struct SensorData {
  bool valid;
  uint32_t sequence;

  int16_t ax, ay, az;
  int16_t temperature;
  int16_t gx, gy, gz;

  uint64_t timestampUs;
  uint64_t periodUs;
};

struct TaskTiming {
  uint64_t timestampUs;
  uint64_t periodUs;
};

// =====================================================
// 6. GLOBAL OBJECTS
// =====================================================

QueueHandle_t loggerQueue = NULL;
QueueHandle_t mqttQueue = NULL;
QueueHandle_t reportQueue = NULL;
QueueHandle_t ledTimingQueue = NULL;

SemaphoreHandle_t serialMutex = NULL;
SemaphoreHandle_t buttonSemaphore = NULL;

// Task handles for stack monitoring
TaskHandle_t sensorTaskHandle = NULL;
TaskHandle_t ledTaskHandle = NULL;
TaskHandle_t reportTaskHandle = NULL;
TaskHandle_t buttonTaskHandle = NULL;
TaskHandle_t loggerTaskHandle = NULL;
TaskHandle_t mqttTaskHandle = NULL;

WiFiClient networkClient;
PubSubClient mqttClient(networkClient);

bool mpuReady = false;
bool littleFSReady = false;

uint32_t sensorSequence = 0;

portMUX_TYPE statsMux = portMUX_INITIALIZER_UNLOCKED;

uint32_t mqttQueueDrops = 0;
uint32_t loggerQueueDrops = 0;
uint32_t sensorErrors = 0;
uint32_t mqttPublished = 0;
uint32_t loggerErrors = 0;
uint32_t wdtSubscribedCount = 0;

bool taskWdtReady = false;

// Set by ButtonEventTask and checked by SensorTask.
volatile bool sensorHangRequested = false;

// =====================================================
// 7. STATISTICS FUNCTIONS
// =====================================================

void incrementCounter(uint32_t &counter) {
  portENTER_CRITICAL(&statsMux);
  counter++;
  portEXIT_CRITICAL(&statsMux);
}

uint32_t readCounter(uint32_t &counter) {
  uint32_t value;

  portENTER_CRITICAL(&statsMux);
  value = counter;
  portEXIT_CRITICAL(&statsMux);

  return value;
}

// =====================================================
// 8. SERIAL MUTEX
// =====================================================

bool acquireSerial() {
  return xSemaphoreTake(serialMutex, portMAX_DELAY) == pdTRUE;
}

void releaseSerial() {
  xSemaphoreGive(serialMutex);
}

void serialLog(const char *message) {
  if (acquireSerial()) {
    Serial.println(message);
    releaseSerial();
  }
}

// =====================================================
// 9. TASK WATCHDOG
// =====================================================

bool initializeTaskWatchdog() {
  esp_task_wdt_config_t config = {};

  config.timeout_ms = WDT_TIMEOUT_MS;
  config.idle_core_mask = (1U << 0) | (1U << 1);
  config.trigger_panic = true;

  esp_err_t result = esp_task_wdt_init(&config);

  if (result == ESP_ERR_INVALID_STATE) {
    Serial.println("[WDT] Already initialized; reconfiguring...");
    result = esp_task_wdt_reconfigure(&config);
  }

  if (result != ESP_OK) {
    Serial.print("[WDT] Initialization failed: ");
    Serial.println(esp_err_to_name(result));
    return false;
  }

  taskWdtReady = true;

  Serial.print("[WDT] Initialized. Timeout: ");
  Serial.print(WDT_TIMEOUT_MS);
  Serial.println(" ms; panic reset enabled");

  return true;
}

bool registerCurrentTaskWithWatchdog(const char *taskName) {
  if (!taskWdtReady) {
    return false;
  }

  esp_err_t result = esp_task_wdt_add(NULL);

  if (result == ESP_OK) {
    incrementCounter(wdtSubscribedCount);

    char message[100];

    snprintf(
      message,
      sizeof(message),
      "[WDT] Subscribed: %s",
      taskName
    );

    serialLog(message);
    return true;
  }

  char message[120];

  snprintf(
    message,
    sizeof(message),
    "[WDT] Subscribe failed for %s: %s",
    taskName,
    esp_err_to_name(result)
  );

  serialLog(message);
  return false;
}

void feedTaskWatchdog(bool subscribed) {
  if (subscribed) {
    esp_task_wdt_reset();
  }
}

// =====================================================
// 10. STACK HIGH-WATER-MARK MONITORING
// =====================================================

void printTaskStackUsage(
  const char *taskName,
  TaskHandle_t taskHandle,
  uint32_t allocatedBytes
) {
  Serial.print("[STACK] ");
  Serial.print(taskName);

  if (taskHandle == NULL) {
    Serial.println(" | Task handle unavailable");
    return;
  }

  const UBaseType_t minimumFreeBytes =
    uxTaskGetStackHighWaterMark(taskHandle);

  const uint32_t peakUsedBytes =
    allocatedBytes > (uint32_t)minimumFreeBytes
      ? allocatedBytes - (uint32_t)minimumFreeBytes
      : 0;

  Serial.print(" | Allocated: ");
  Serial.print(allocatedBytes);
  Serial.print(" B | Minimum free: ");
  Serial.print((uint32_t)minimumFreeBytes);
  Serial.print(" B | Peak used: ");
  Serial.print(peakUsedBytes);
  Serial.println(" B");
}

void printAllTaskStackUsage() {
  Serial.println("---------- STACK HIGH-WATER MARKS ----------");

  printTaskStackUsage(
    "SensorAcquisition",
    sensorTaskHandle,
    SENSOR_STACK_SIZE
  );

  printTaskStackUsage(
    "LEDHeartbeat",
    ledTaskHandle,
    LED_STACK_SIZE
  );

  printTaskStackUsage(
    "SerialReporter",
    reportTaskHandle,
    REPORT_STACK_SIZE
  );

  printTaskStackUsage(
    "ButtonEvent",
    buttonTaskHandle,
    BUTTON_STACK_SIZE
  );

  printTaskStackUsage(
    "LittleFSLogger",
    loggerTaskHandle,
    LOGGER_STACK_SIZE
  );

  printTaskStackUsage(
    "MQTTPublisher",
    mqttTaskHandle,
    MQTT_STACK_SIZE
  );

  Serial.println("--------------------------------------------");
}

// =====================================================
// 11. BUTTON INTERRUPT
// =====================================================

void IRAM_ATTR buttonISR() {
  BaseType_t higherPriorityTaskWoken = pdFALSE;

  xSemaphoreGiveFromISR(
    buttonSemaphore,
    &higherPriorityTaskWoken
  );

  if (higherPriorityTaskWoken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

// =====================================================
// 12. MPU6050 REGISTER FUNCTIONS
// =====================================================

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
  uint16_t value = ((uint16_t)high << 8) | low;
  return (int16_t)value;
}

// =====================================================
// 13. MPU6050 INITIALIZATION
// =====================================================

bool initializeMPU6050() {
  uint8_t deviceID = 0;

  if (!readRegister(WHO_AM_I_REG, deviceID)) {
    return false;
  }

  if (deviceID != 0x68) {
    return false;
  }

  if (!writeRegister(PWR_MGMT_1, 0x00)) {
    return false;
  }

  if (!writeRegister(ACCEL_CONFIG, 0x00)) {
    return false;
  }

  if (!writeRegister(GYRO_CONFIG, 0x00)) {
    return false;
  }

  vTaskDelay(pdMS_TO_TICKS(100));
  return true;
}

// =====================================================
// 14. MPU6050 DATA ACQUISITION
// =====================================================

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

  data->temperature = makeSignedValue(raw[6], raw[7]);

  data->gx = makeSignedValue(raw[8], raw[9]);
  data->gy = makeSignedValue(raw[10], raw[11]);
  data->gz = makeSignedValue(raw[12], raw[13]);

  return true;
}

// =====================================================
// 15. SENSOR CONVERSION
// =====================================================

float accelX(const SensorData &s) {
  return s.ax / 16384.0f;
}

float accelY(const SensorData &s) {
  return s.ay / 16384.0f;
}

float accelZ(const SensorData &s) {
  return s.az / 16384.0f;
}

float gyroX(const SensorData &s) {
  return s.gx / 131.0f;
}

float gyroY(const SensorData &s) {
  return s.gy / 131.0f;
}

float gyroZ(const SensorData &s) {
  return s.gz / 131.0f;
}

float sensorTemperature(const SensorData &s) {
  return (s.temperature / 340.0f) + 36.53f;
}

// =====================================================
// 16. LITTLEFS INITIALIZATION
// =====================================================

bool initializeLittleFS() {
  if (!LittleFS.begin(true)) {
    Serial.println("[LITTLEFS] Mount failed");
    return false;
  }

  Serial.println("[LITTLEFS] Mounted successfully");

  if (!LittleFS.exists(LOG_FILE)) {
    File file = LittleFS.open(LOG_FILE, FILE_WRITE);

    if (!file) {
      Serial.println("[LITTLEFS] Cannot create log file");
      return false;
    }

    file.println(
      "sequence,uptime_ms,accel_x,accel_y,accel_z,"
      "gyro_x,gyro_y,gyro_z,temperature"
    );

    file.close();
  }

  Serial.print("[LITTLEFS] Total bytes: ");
  Serial.println(LittleFS.totalBytes());

  return true;
}

// =====================================================
// 17. LITTLEFS FILE ROTATION
// =====================================================

bool rotateLogFile() {
  if (LittleFS.exists(ARCHIVE_FILE)) {
    LittleFS.remove(ARCHIVE_FILE);
  }

  if (LittleFS.exists(LOG_FILE)) {
    if (!LittleFS.rename(LOG_FILE, ARCHIVE_FILE)) {
      serialLog("[LITTLEFS] File rename failed");
      return false;
    }
  }

  File file = LittleFS.open(LOG_FILE, FILE_WRITE);

  if (!file) {
    return false;
  }

  file.println(
    "sequence,uptime_ms,accel_x,accel_y,accel_z,"
    "gyro_x,gyro_y,gyro_z,temperature"
  );

  file.close();

  serialLog("[LITTLEFS] Log rotated successfully");
  return true;
}

// =====================================================
// 18. WRITE SENSOR DATA TO LITTLEFS
// =====================================================

bool writeSensorLog(const SensorData &s) {
  char record[220];

  int length = snprintf(
    record,
    sizeof(record),

    "%lu,%llu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n",

    (unsigned long)s.sequence,
    (unsigned long long)(s.timestampUs / 1000ULL),

    accelX(s),
    accelY(s),
    accelZ(s),

    gyroX(s),
    gyroY(s),
    gyroZ(s),

    sensorTemperature(s)
  );

  if (length < 0 || length >= (int)sizeof(record)) {
    return false;
  }

  File file = LittleFS.open(LOG_FILE, FILE_APPEND);

  if (!file) {
    return false;
  }

  bool needsRotation =
    file.size() + (size_t)length > LOG_ROTATE_BYTES;

  file.close();

  if (needsRotation && !rotateLogFile()) {
    return false;
  }

  file = LittleFS.open(LOG_FILE, FILE_APPEND);

  if (!file) {
    return false;
  }

  size_t written = file.print(record);
  file.close();

  return written == (size_t)length;
}

// =====================================================
// 19. TASK 1: SENSOR ACQUISITION
// =====================================================

void sensorTask(void *parameter) {
  SensorData sample = {};

  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("SensorAcquisition");

  TickType_t lastWakeTime = xTaskGetTickCount();
  uint64_t previousStartUs = 0;

  while (true) {

    if (sensorHangRequested) {
      serialLog("[TEST] Sensor task is intentionally hanging");
      serialLog("[TEST] Sensor task will stop feeding the watchdog");

      while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
      }
    }

    feedTaskWatchdog(wdtSubscribed);

    uint64_t startUs = esp_timer_get_time();

    sample.timestampUs = startUs;

    sample.periodUs =
      previousStartUs == 0
      ? 0
      : startUs - previousStartUs;

    previousStartUs = startUs;

    sample.sequence = ++sensorSequence;

    sample.valid = mpuReady && readMPU6050(&sample);

    if (sample.valid) {
      xQueueOverwrite(reportQueue, &sample);

      if (loggerQueue != NULL) {
        if (xQueueSend(loggerQueue, &sample, 0) != pdPASS) {
          incrementCounter(loggerQueueDrops);
        }
      }

      if (xQueueSend(mqttQueue, &sample, 0) != pdPASS) {
        incrementCounter(mqttQueueDrops);
      }

    } else {
      incrementCounter(sensorErrors);
    }

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(SENSOR_PERIOD_MS)
    );
  }
}

// =====================================================
// 20. TASK 2: LED HEARTBEAT
// =====================================================

void ledTask(void *parameter) {
  bool ledState = false;

  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("LEDHeartbeat");

  TickType_t lastWakeTime = xTaskGetTickCount();
  uint64_t previousStartUs = 0;

  TaskTiming timing = {};

  while (true) {
    feedTaskWatchdog(wdtSubscribed);

    uint64_t startUs = esp_timer_get_time();

    timing.timestampUs = startUs;

    timing.periodUs =
      previousStartUs == 0
      ? 0
      : startUs - previousStartUs;

    previousStartUs = startUs;

    ledState = !ledState;
    digitalWrite(LED_PIN, ledState);

    xQueueOverwrite(ledTimingQueue, &timing);

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(LED_PERIOD_MS)
    );
  }
}

// =====================================================
// 21. TASK 3: SERIAL REPORTING
// =====================================================

void serialReportTask(void *parameter) {
  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("SerialReporter");

  TickType_t lastWakeTime = xTaskGetTickCount();

  SensorData sample = {};
  TaskTiming ledTiming = {};

  uint64_t previousStartUs = 0;

  while (true) {
    feedTaskWatchdog(wdtSubscribed);

    vTaskDelayUntil(
      &lastWakeTime,
      pdMS_TO_TICKS(REPORT_PERIOD_MS)
    );

    uint64_t nowUs = esp_timer_get_time();

    uint64_t reportPeriod =
      previousStartUs == 0
      ? 0
      : nowUs - previousStartUs;

    previousStartUs = nowUs;

    bool hasSensor =
      xQueueReceive(reportQueue, &sample, 0) == pdPASS;

    xQueueReceive(ledTimingQueue, &ledTiming, 0);

    if (!acquireSerial()) {
      continue;
    }

    Serial.println();
    Serial.println("========== WEEK 4 SENSOR REPORT ==========");

    if (hasSensor && sample.valid) {
      Serial.print("[SENSOR] Sequence: ");
      Serial.println(sample.sequence);

      Serial.print("Accel X: ");
      Serial.print(accelX(sample), 2);
      Serial.print(" g | Y: ");
      Serial.print(accelY(sample), 2);
      Serial.print(" g | Z: ");
      Serial.print(accelZ(sample), 2);
      Serial.println(" g");

      Serial.print("Gyro X: ");
      Serial.print(gyroX(sample), 2);
      Serial.print(" dps | Y: ");
      Serial.print(gyroY(sample), 2);
      Serial.print(" dps | Z: ");
      Serial.print(gyroZ(sample), 2);
      Serial.println(" dps");

      Serial.print("Temperature: ");
      Serial.print(sensorTemperature(sample), 2);
      Serial.println(" C");

      Serial.print("Sensor period: ");
      Serial.print(sample.periodUs / 1000.0, 2);
      Serial.println(" ms");

    } else {
      Serial.println("[REPORT] Waiting for sensor data");
    }

    Serial.print("[REPORT] Execution period: ");
    Serial.print(reportPeriod / 1000.0, 2);
    Serial.println(" ms");

    Serial.print("[LED] Period: ");
    Serial.print(ledTiming.periodUs / 1000.0, 2);
    Serial.println(" ms");

    Serial.print("[MQTT] Buffered messages: ");
    Serial.println(uxQueueMessagesWaiting(mqttQueue));

    Serial.print("[MQTT] Published messages: ");
    Serial.println(readCounter(mqttPublished));

    Serial.print("[WDT] Subscribed application tasks: ");
    Serial.print(readCounter(wdtSubscribedCount));
    Serial.print("/");
    Serial.println(WDT_EXPECTED_TASKS);

    Serial.print("[MQTT] Queue overflow count: ");
    Serial.println(readCounter(mqttQueueDrops));

    Serial.print("[LOGGER] Queue overflow count: ");
    Serial.println(readCounter(loggerQueueDrops));

    Serial.print("[SENSOR] Read error count: ");
    Serial.println(readCounter(sensorErrors));

    printAllTaskStackUsage();

    Serial.println("==========================================");

    releaseSerial();
  }
}

// =====================================================
// 22. TASK 4: BUTTON EVENT
// =====================================================

void buttonEventTask(void *parameter) {
  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("ButtonEvent");

  while (true) {
    feedTaskWatchdog(wdtSubscribed);

    if (xSemaphoreTake(
          buttonSemaphore,
          pdMS_TO_TICKS(1000)) == pdTRUE) {

      if (acquireSerial()) {
        Serial.println();
        Serial.println("[BUTTON] GPIO18 interrupt received");
        Serial.println("[BUTTON] Binary semaphore received");

        releaseSerial();
      }

      sensorHangRequested = true;

      serialLog("[TEST] Sensor hang requested by GPIO18");
    }
  }
}

// =====================================================
// 23. TASK 5: LITTLEFS LOGGER
// =====================================================

void loggerTask(void *parameter) {
  SensorData sample;

  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("LittleFSLogger");

  uint32_t successfulWrites = 0;
  uint32_t lastStatusTime = millis();

  while (true) {
    feedTaskWatchdog(wdtSubscribed);

    if (xQueueReceive(
          loggerQueue,
          &sample,
          pdMS_TO_TICKS(500)) == pdPASS) {

      if (sample.valid) {
        if (writeSensorLog(sample)) {
          successfulWrites++;
        } else {
          incrementCounter(loggerErrors);
          serialLog("[LITTLEFS] Write failed");
        }
      }
    }

    if (millis() - lastStatusTime >= 10000) {
      lastStatusTime = millis();

      char message[100];

      snprintf(
        message,
        sizeof(message),
        "[LITTLEFS] Records written: %lu | Used bytes: %lu",
        (unsigned long)successfulWrites,
        (unsigned long)LittleFS.usedBytes()
      );

      serialLog(message);
    }
  }
}

// =====================================================
// 24. TASK 6: MQTT PUBLISHER
// =====================================================

void mqttPublisherTask(void *parameter) {
  const bool wdtSubscribed =
    registerCurrentTaskWithWatchdog("MQTTPublisher");

  char clientId[48];

  snprintf(
    clientId,
    sizeof(clientId),
    "sensorhub-%08lx",
    (unsigned long)esp_random()
  );

  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.setKeepAlive(30);
  mqttClient.setSocketTimeout(5);

  if (!mqttClient.setBufferSize(512)) {
    serialLog("[MQTT] Warning: Buffer allocation failed");
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD,
    6
  );

  uint32_t lastWifiAttempt = millis();
  uint32_t lastMqttAttempt = 0;

  bool wifiReported = false;

  serialLog("[WIFI] Connection started");

  while (true) {
    feedTaskWatchdog(wdtSubscribed);

    uint32_t now = millis();

    if (WiFi.status() != WL_CONNECTED) {
      if (mqttClient.connected()) {
        mqttClient.disconnect();
        serialLog("[MQTT] Disconnected: Wi-Fi lost");
      }

      wifiReported = false;
      lastMqttAttempt = 0;

      if (now - lastWifiAttempt >= 10000) {
        serialLog("[WIFI] Reconnecting...");

        WiFi.reconnect();

        lastWifiAttempt = now;
      }

      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    if (!wifiReported) {
      wifiReported = true;

      serialLog("[WIFI] Connected successfully");

      if (acquireSerial()) {
        Serial.print("[WIFI] IP Address: ");
        Serial.println(WiFi.localIP());

        releaseSerial();
      }
    }

    if (!mqttClient.connected()) {
      if (lastMqttAttempt == 0 ||
          now - lastMqttAttempt >= 5000) {

        lastMqttAttempt = now;

        serialLog("[MQTT] Looking up broker...");

        IPAddress brokerIP;

        if (WiFi.hostByName(MQTT_HOST, brokerIP)) {
          if (acquireSerial()) {
            Serial.print("[MQTT] Broker IP: ");
            Serial.println(brokerIP);

            releaseSerial();
          }

          serialLog("[MQTT] Connecting to broker...");

          if (mqttClient.connect(clientId)) {
            serialLog("[MQTT] Connected successfully");

            if (acquireSerial()) {
              Serial.print("[MQTT] Topic: ");
              Serial.println(MQTT_TOPIC);

              releaseSerial();
            }

          } else {
            int state = mqttClient.state();
            const char *reason = "Unknown error";

            switch (state) {
              case -4: reason = "Connection timeout"; break;
              case -3: reason = "Connection lost"; break;
              case -2: reason = "TCP connection failed"; break;
              case -1: reason = "MQTT disconnected"; break;
              case 1:  reason = "Bad MQTT protocol"; break;
              case 2:  reason = "Bad client ID"; break;
              case 3:  reason = "Broker unavailable"; break;
              case 4:  reason = "Bad credentials"; break;
              case 5:  reason = "Not authorized"; break;
            }

            char message[140];

            snprintf(
              message,
              sizeof(message),
              "[MQTT] Failed: %s (state %d)",
              reason,
              state
            );

            serialLog(message);
          }

        } else {
          serialLog("[MQTT] DNS lookup failed");
        }
      }

      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    mqttClient.loop();

    SensorData sample;

    if (xQueueReceive(mqttQueue, &sample, 0) == pdPASS) {
      if (!sample.valid) {
        continue;
      }

      char payload[320];

      int length = snprintf(
        payload,
        sizeof(payload),

        "{"
        "\"sequence\":%lu,"
        "\"uptime_ms\":%llu,"
        "\"accel_x\":%.2f,"
        "\"accel_y\":%.2f,"
        "\"accel_z\":%.2f,"
        "\"gyro_x\":%.2f,"
        "\"gyro_y\":%.2f,"
        "\"gyro_z\":%.2f,"
        "\"temperature\":%.2f"
        "}",

        (unsigned long)sample.sequence,

        (unsigned long long)(sample.timestampUs / 1000ULL),

        accelX(sample),
        accelY(sample),
        accelZ(sample),

        gyroX(sample),
        gyroY(sample),
        gyroZ(sample),

        sensorTemperature(sample)
      );

      bool published = false;

      if (length > 0 && length < (int)sizeof(payload)) {
        published = mqttClient.publish(
          MQTT_TOPIC,
          payload
        );
      }

      if (published) {
        incrementCounter(mqttPublished);

        if (sample.sequence % 5 == 0) {
          char message[80];

          snprintf(
            message,
            sizeof(message),
            "[MQTT] Published sequence: %lu",
            (unsigned long)sample.sequence
          );

          serialLog(message);
        }

      } else {
        if (xQueueSendToFront(
              mqttQueue,
              &sample,
              0) != pdPASS) {

          incrementCounter(mqttQueueDrops);
        }

        char message[100];

        snprintf(
          message,
          sizeof(message),
          "[MQTT] Publish failed. State: %d",
          mqttClient.state()
        );

        serialLog(message);

        mqttClient.disconnect();
      }

    } else {
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
}

// =====================================================
// 25. ARDUINO SETUP
// =====================================================

void setup() {
  Serial.begin(115200);

  Serial.print("[SYSTEM] ESP-IDF Version: ");
  Serial.println(ESP.getSdkVersion());

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Serial.println();
  Serial.println("========================================");
  Serial.println(" ESP32 MULTITASKING SENSOR HUB");
  Serial.println(" WEEK 4 - WATCHDOG + STACK MONITORING");
  Serial.println("========================================");

  // CREATE SYNCHRONIZATION OBJECTS
  serialMutex = xSemaphoreCreateMutex();
  buttonSemaphore = xSemaphoreCreateBinary();

  if (serialMutex == NULL ||
      buttonSemaphore == NULL) {

    Serial.println("[FATAL] Semaphore creation failed");

    while (true) {
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }

  Serial.println("[BOOT] Mutex created");
  Serial.println("[BOOT] Button semaphore created");

  // INITIALIZE TASK WATCHDOG
  if (!initializeTaskWatchdog()) {
    Serial.println("[FATAL] Watchdog initialization failed");

    while (true) {
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }

  // INITIALIZE I2C
  Wire.begin(MPU_SDA, MPU_SCL);
  Wire.setClock(100000);

  Serial.println("[BOOT] I2C initialized");

  mpuReady = initializeMPU6050();

  Serial.println(
    mpuReady
      ? "[MPU6050] Detected at 0x68"
      : "[MPU6050] Detection failed"
  );

  // INITIALIZE LITTLEFS
  littleFSReady = initializeLittleFS();

  // CREATE QUEUES
  reportQueue = xQueueCreate(
    1,
    sizeof(SensorData)
  );

  ledTimingQueue = xQueueCreate(
    1,
    sizeof(TaskTiming)
  );

  mqttQueue = xQueueCreate(
    MQTT_QUEUE_SIZE,
    sizeof(SensorData)
  );

  if (littleFSReady) {
    loggerQueue = xQueueCreate(
      LOGGER_QUEUE_SIZE,
      sizeof(SensorData)
    );
  }

  if (reportQueue == NULL ||
      ledTimingQueue == NULL ||
      mqttQueue == NULL ||
      (littleFSReady && loggerQueue == NULL)) {

    Serial.println("[FATAL] Queue creation failed");

    while (true) {
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }

  Serial.println("[BOOT] Report queue created");
  Serial.println("[BOOT] MQTT queue created");

  if (littleFSReady) {
    Serial.println("[BOOT] Logger queue created");
  } else {
    Serial.println("[WARNING] Local logging unavailable");
  }

  // CREATE SENSOR TASK
  BaseType_t sensorResult = xTaskCreate(
    sensorTask,
    "SensorAcquisition",
    SENSOR_STACK_SIZE,
    NULL,
    SENSOR_PRIORITY,
    &sensorTaskHandle
  );

  // CREATE LED TASK
  BaseType_t ledResult = xTaskCreate(
    ledTask,
    "LEDHeartbeat",
    LED_STACK_SIZE,
    NULL,
    LED_PRIORITY,
    &ledTaskHandle
  );

  // CREATE SERIAL REPORTING TASK
  BaseType_t reportResult = xTaskCreate(
    serialReportTask,
    "SerialReporter",
    REPORT_STACK_SIZE,
    NULL,
    REPORT_PRIORITY,
    &reportTaskHandle
  );

  // CREATE BUTTON EVENT TASK
  BaseType_t buttonResult = xTaskCreate(
    buttonEventTask,
    "ButtonEvent",
    BUTTON_STACK_SIZE,
    NULL,
    BUTTON_PRIORITY,
    &buttonTaskHandle
  );

  // CREATE LOGGER TASK
  BaseType_t loggerResult = pdFAIL;

  if (littleFSReady) {
    loggerResult = xTaskCreate(
      loggerTask,
      "LittleFSLogger",
      LOGGER_STACK_SIZE,
      NULL,
      LOGGER_PRIORITY,
      &loggerTaskHandle
    );
  }

  // CREATE MQTT PUBLISHER TASK
  BaseType_t mqttResult = xTaskCreate(
    mqttPublisherTask,
    "MQTTPublisher",
    MQTT_STACK_SIZE,
    NULL,
    MQTT_PRIORITY,
    &mqttTaskHandle
  );

  // TASK STATUS
  Serial.println();
  Serial.println("========== TASK STATUS ==========");

  Serial.print("Sensor: ");
  Serial.println(sensorResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("LED: ");
  Serial.println(ledResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("Serial Reporter: ");
  Serial.println(reportResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("Button Event: ");
  Serial.println(buttonResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.print("LittleFS Logger: ");
  Serial.println(loggerResult == pdPASS ? "SUCCESS" : "UNAVAILABLE");

  Serial.print("MQTT Publisher: ");
  Serial.println(mqttResult == pdPASS ? "SUCCESS" : "FAILED");

  Serial.println("=================================");

  // ATTACH GPIO18 INTERRUPT
  if (buttonResult == pdPASS) {
    attachInterrupt(
      digitalPinToInterrupt(BUTTON_PIN),
      buttonISR,
      FALLING
    );

    Serial.println("[BOOT] GPIO18 interrupt attached");
  }

  Serial.println("[BOOT] Week 4 initialization complete");
  Serial.println("[BOOT] Stack monitoring is active");
  Serial.println("[BOOT] Press GPIO18 ONCE only to rerun the watchdog hang test");
  Serial.println("=================================");
}

// =====================================================
// 26. REQUIRED ARDUINO LOOP
// =====================================================

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}