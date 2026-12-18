
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <esp_timer.h>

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

#define LOGGER_QUEUE_SIZE  32
#define MQTT_QUEUE_SIZE    128

// =====================================================
// 5. DATA STRUCTURES
// =====================================================

struct SensorData {
  bool valid;
  uint32_t sequence;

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

// =====================================================
// 6. GLOBAL OBJECTS
// =====================================================

QueueHandle_t loggerQueue = NULL;
QueueHandle_t mqttQueue = NULL;
QueueHandle_t reportQueue = NULL;
QueueHandle_t ledTimingQueue = NULL;

SemaphoreHandle_t serialMutex = NULL;
SemaphoreHandle_t buttonSemaphore = NULL;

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

// TEMPORARY WIFI RECOVERY TEST FLAG
volatile bool wifiRecoveryTestRequested = false;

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
// 9. BUTTON INTERRUPT
// =====================================================

void IRAM_ATTR buttonISR() {

  // Temporary recovery test trigger
  wifiRecoveryTestRequested = true;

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
// 10. MPU6050 REGISTER FUNCTIONS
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
// 11. MPU6050 INITIALIZATION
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
// 12. MPU6050 DATA ACQUISITION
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
// 13. SENSOR CONVERSION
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
// 14. LITTLEFS INITIALIZATION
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
// 15. LITTLEFS FILE ROTATION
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
// 16. WRITE SENSOR DATA TO LITTLEFS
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
// 17. TASK 1: SENSOR ACQUISITION
// Priority: 4 | Period: 200 ms
// =====================================================

void sensorTask(void *parameter) {
  SensorData sample = {};

  TickType_t lastWakeTime = xTaskGetTickCount();

  uint64_t previousStartUs = 0;

  while (true) {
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
// 18. TASK 2: LED HEARTBEAT
// Priority: 1 | Period: 500 ms
// =====================================================

void ledTask(void *parameter) {
  bool ledState = false;

  TickType_t lastWakeTime = xTaskGetTickCount();

  uint64_t previousStartUs = 0;

  TaskTiming timing = {};

  while (true) {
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
// 19. TASK 3: SERIAL REPORTING
// Priority: 2 | Period: 1000 ms
// =====================================================

void serialReportTask(void *parameter) {
  TickType_t lastWakeTime = xTaskGetTickCount();

  SensorData sample = {};
  TaskTiming ledTiming = {};

  uint64_t previousStartUs = 0;

  while (true) {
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
    Serial.println("========== WEEK 3 SENSOR REPORT ==========");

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

    Serial.print("[MQTT] Queue overflow count: ");
    Serial.println(readCounter(mqttQueueDrops));

    Serial.print("[LOGGER] Queue overflow count: ");
    Serial.println(readCounter(loggerQueueDrops));

    Serial.print("[SENSOR] Read error count: ");
    Serial.println(readCounter(sensorErrors));

    Serial.println("==========================================");

    releaseSerial();
  }
}

// =====================================================
// 20. TASK 4: BUTTON EVENT
// Priority: 3
// =====================================================

void buttonEventTask(void *parameter) {
  while (true) {
    if (xSemaphoreTake(
          buttonSemaphore,
          portMAX_DELAY) == pdTRUE) {

      if (acquireSerial()) {
        Serial.println();
        Serial.println("[BUTTON] GPIO18 interrupt received");
        Serial.println("[BUTTON] Binary semaphore received");
        Serial.println("[BUTTON] Recovery test requested");

        releaseSerial();
      }
    }
  }
}

// =====================================================
// 21. TASK 5: LITTLEFS LOGGER
// Priority: 2
// =====================================================

void loggerTask(void *parameter) {
  SensorData sample;

  uint32_t successfulWrites = 0;
  uint32_t lastStatusTime = millis();

  while (true) {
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
// 22. TASK 6: MQTT PUBLISHER + RECOVERY TEST
// Priority: 3
// =====================================================

void mqttPublisherTask(void *parameter) {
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

  // Temporary one-shot test flags
  bool recoveryTestStarted = false;
  bool recoveryWifiReported = false;
  bool recoveryMqttReported = false;
  bool recoveryTestCompleted = false;

  serialLog("[WIFI] Connection started");
  serialLog("[TEST] Press GPIO18 once after MQTT connects");

  while (true) {
    uint32_t now = millis();

    // -----------------------------------------------
    // TEMPORARY TEST: INTENTIONAL DISCONNECTION
    // -----------------------------------------------

    if (wifiRecoveryTestRequested &&
        !recoveryTestStarted &&
        WiFi.status() == WL_CONNECTED &&
        mqttClient.connected()) {

      wifiRecoveryTestRequested = false;
      recoveryTestStarted = true;

      serialLog("[TEST] Starting Wi-Fi/MQTT recovery test");
      serialLog("[TEST] Disconnecting MQTT and Wi-Fi intentionally");

      WiFi.setAutoReconnect(false);

      mqttClient.disconnect();

      WiFi.disconnect(false, false);

      // Keep Wi-Fi offline for approximately 10 seconds
      // before the explicit reconnection attempt.
      lastWifiAttempt = millis();
      lastMqttAttempt = 0;

      wifiReported = false;

      serialLog("[TEST] Wi-Fi disconnect requested");

      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    // -----------------------------------------------
    // 1. WIFI CONNECTION MANAGEMENT
    // -----------------------------------------------

    if (WiFi.status() != WL_CONNECTED) {

      if (mqttClient.connected()) {
        mqttClient.disconnect();
        serialLog("[MQTT] Disconnected: Wi-Fi unavailable");
      }

      wifiReported = false;

      if (now - lastWifiAttempt >= 10000) {
        serialLog("[WIFI] Reconnecting...");

        WiFi.reconnect();

        lastWifiAttempt = now;
      }

      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    // -----------------------------------------------
    // 2. WIFI CONNECTED
    // -----------------------------------------------

    if (!wifiReported) {
      wifiReported = true;

      WiFi.setAutoReconnect(true);

      serialLog("[WIFI] Connected successfully");

      if (acquireSerial()) {
        Serial.print("[WIFI] IP Address: ");
        Serial.println(WiFi.localIP());

        releaseSerial();
      }

      if (recoveryTestStarted && !recoveryWifiReported) {
        recoveryWifiReported = true;
        serialLog("[TEST] Wi-Fi recovery successful");
      }
    }

    // -----------------------------------------------
    // 3. MQTT RECONNECTION
    // -----------------------------------------------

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

            if (recoveryTestStarted && !recoveryMqttReported) {
              recoveryMqttReported = true;
              serialLog("[TEST] MQTT recovery successful");
            }

            if (recoveryWifiReported &&
                recoveryMqttReported &&
                !recoveryTestCompleted) {

              recoveryTestCompleted = true;
              serialLog("[TEST] Wi-Fi and MQTT recovery test completed");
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

    // -----------------------------------------------
    // 4. MQTT CONNECTED - PROCESS QUEUED READINGS
    // -----------------------------------------------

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
        published = mqttClient.publish(MQTT_TOPIC, payload);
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
        // Preserve failed reading at the front of the queue.
        if (xQueueSendToFront(mqttQueue, &sample, 0) != pdPASS) {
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
// 23. ARDUINO SETUP
// =====================================================

void setup() {
  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Serial.println();
  Serial.println("========================================");
  Serial.println(" ESP32 MULTITASKING SENSOR HUB");
  Serial.println(" WEEK 3 - STORAGE AND CONNECTIVITY");
  Serial.println(" TEMPORARY WIFI/MQTT RECOVERY TEST");
  Serial.println("========================================");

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

  // Initialize I2C
  Wire.begin(MPU_SDA, MPU_SCL);
  Wire.setClock(100000);

  Serial.println("[BOOT] I2C initialized");

  mpuReady = initializeMPU6050();

  Serial.println(
    mpuReady
      ? "[MPU6050] Detected at 0x68"
      : "[MPU6050] Detection failed"
  );

  // Initialize LittleFS
  littleFSReady = initializeLittleFS();

  // Create queues
  reportQueue = xQueueCreate(1, sizeof(SensorData));

  ledTimingQueue = xQueueCreate(1, sizeof(TaskTiming));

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

  // Create sensor task
  BaseType_t sensorResult = xTaskCreate(
    sensorTask,
    "SensorAcquisition",
    4096,
    NULL,
    SENSOR_PRIORITY,
    NULL
  );

  // Create LED task
  BaseType_t ledResult = xTaskCreate(
    ledTask,
    "LEDHeartbeat",
    3072,
    NULL,
    LED_PRIORITY,
    NULL
  );

  // Create reporting task
  BaseType_t reportResult = xTaskCreate(
    serialReportTask,
    "SerialReporter",
    4096,
    NULL,
    REPORT_PRIORITY,
    NULL
  );

  // Create button task
  BaseType_t buttonResult = xTaskCreate(
    buttonEventTask,
    "ButtonEvent",
    3072,
    NULL,
    BUTTON_PRIORITY,
    NULL
  );

  // Create logger task
  BaseType_t loggerResult = pdFAIL;

  if (littleFSReady) {
    loggerResult = xTaskCreate(
      loggerTask,
      "LittleFSLogger",
      4096,
      NULL,
      LOGGER_PRIORITY,
      NULL
    );
  }

  // Create MQTT task
  BaseType_t mqttResult = xTaskCreate(
    mqttPublisherTask,
    "MQTTPublisher",
    6144,
    NULL,
    MQTT_PRIORITY,
    NULL
  );

  // Task status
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

  // Attach button interrupt
  if (buttonResult == pdPASS) {
    attachInterrupt(
      digitalPinToInterrupt(BUTTON_PIN),
      buttonISR,
      FALLING
    );

    Serial.println("[BOOT] GPIO18 interrupt attached");
  }

  Serial.println("[BOOT] Week 3 initialization complete");
  Serial.println("[BOOT] WiFi and MQTT connecting...");
  Serial.println("[BOOT] Press GPIO18 once after MQTT connects to test recovery");
  Serial.println("=================================");
}

// =====================================================
// 24. REQUIRED ARDUINO LOOP
// =====================================================

void loop() {
  // All application activities run in FreeRTOS tasks.
  vTaskDelay(pdMS_TO_TICKS(1000));
}
