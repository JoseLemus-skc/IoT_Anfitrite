#include <WiFi.h>
#include <time.h>
#include "esp_sntp.h"

// Compilation-time constants
// ---------------------------------------------------------
constexpr uint32_t DEEP_SLEEP_TIME_SEC = 60; // 60 para tests - 3530 para funcionamiento normal
constexpr size_t   MAX_OFFLINE         = 26;

constexpr unsigned long INTERVALO_WIFI = 15000;

const int UMBRAL_LUZ = 500; // Checar bien



// Setup reloj interno
// ---------------------------------------------------------
// NO TOCAR - Lowkey no se que hace esto pero el wey del tutorial lo puso asi que NO TOCAR
constexpr time_t VALID_EPOCH = 1700000000;  
RTC_DATA_ATTR bool offsetKnown = false;
RTC_DATA_ATTR uint32_t relativeOffset = 0;
// NO TOCAR



// WiFi
// ---------------------------------------------------------
const char* WIFI_SSID = "";
const char* WIFI_PASS = "";

// UBIDOTS
// ---------------------------------------------------------



// Sensor pins
// ---------------------------------------------------------
#define ECHO_PIN       34    // AJ-SR04M ECHO
#define TRIG_PIN       26    // AJ-SR04M TRIG
#define PHOTO_PIN      35    // Photoresistor output

// LED pins
// ---------------------------------------------------------
#define LED_SUCCESS    33
#define LED_SENSOR     32
#define LED_ERROR      25
#define LED_SRAM       21



// Date format
// ---------------------------------------------------------
struct DateTime{
  short minute;
  short hour;
  short day;
  short month;
  short year;
};



// Per cycle success tracker
// ---------------------------------------------------------
struct SuccessManager {
  bool WIFI_CONNECTION = false;
  bool SR04M_READ = false;
  bool PHOTORESISTOR_READ = false;
  bool QUEUE_SUCCESS = false;
  bool UBIDOTS_UPLOAD = false;
};



// Measurement structure
// ---------------------------------------------------------
struct Measurement{
  uint32_t timestamp;
  int distance;
  bool exposure;
  bool error_flag;
};

// Queue array storage
// ---------------------------------------------------------
template <typename T, size_t SIZE>
struct QueueStorage {
    T arr[SIZE];

    size_t front = 0;
    size_t rear = 0;
    size_t count = 0;
};

// Queue functions
// ---------------------------------------------------------
template <typename T, size_t SIZE>
class CircularQueue {
private:
    QueueStorage<T, SIZE>* storage;

public:
    CircularQueue(QueueStorage<T, SIZE>& queue_object) {
        storage = &queue_object;
    }

    bool isEmpty() const {
        return storage->count == 0;
    }

    bool isFull() const {
        return storage->count == SIZE;
    }

    bool enqueue(const T& node) {
        if (isFull()) {
            return false;
        }

        storage->arr[storage->rear] = node;

        storage->rear = (storage->rear + 1) % SIZE;
        storage->count++;

        return true;
    }

    void dequeue() {
        if (isEmpty()) {
            return;
        }

        storage->front = (storage->front + 1) % SIZE;
        storage->count--;

        return;
    }

    bool peek(T& node) const {
        if (isEmpty()) {
            return false;
        }

        node = storage->arr[storage->front];
        return true;
    }

    size_t size() const {
        return storage->count;
    }
};

// Offline Storage 
// ---------------------------------------------------------
RTC_DATA_ATTR QueueStorage<Measurement, MAX_OFFLINE> offlineStorage;



// LED Feedback functions
// ---------------------------------------------------------
void turnLED(int led, int duration) {
    digitalWrite(led, HIGH);
    delay(duration);
    digitalWrite(led, LOW);
}

void blinkLED(int led, int duration) {
    for (int i = 0; i < 5; i++) {
      digitalWrite(led, HIGH);
      delay(duration);
      digitalWrite(led, LOW);
      delay(duration);
    }
}

void operationFeedback(bool success) {
    if (success) {
        turnLED(LED_SUCCESS, 250);
    }
    else {
        turnLED(LED_ERROR, 250);
    }
}

void sensorLED(int led, bool success) {
    digitalWrite(led, HIGH);
    delay(750);
    digitalWrite(led, LOW);
    delay(150);

    operationFeedback(success);
    delay(500);
}

// LED Feedback order
// ---------------------------------------------------------
void userFeedback(const SuccessManager& status) {

    // WIFI
    blinkLED(LED_SUCCESS,250);

    if (!status.WIFI_CONNECTION) {
        turnLED(LED_ERROR, 500);
    }

    delay(500);

    // SENSOR
    sensorLED(LED_SENSOR, status.SR04M_READ);
    sensorLED(LED_SENSOR, status.PHOTORESISTOR_READ);

    delay(500);

    // UBIDOTS/QUEUE
    if (status.WIFI_CONNECTION) {
        blinkLED(LED_SUCCESS, 250);
        operationFeedback(status.UBIDOTS_UPLOAD);
    }
    else {
        blinkLED(LED_SRAM, 250);
        operationFeedback(status.QUEUE_SUCCESS);
    }
}

// NO TOCAR
bool timestampToGlobal(uint32_t timestamp, DateTime &out) {
  if (timestamp < VALID_EPOCH){
    if (!offsetKnown){
      return false;
    }
    timestamp += relativeOffset;
  }

  time_t t = timestamp;
  struct tm tmv;
  gmtime_r(&t, &tmv);

  out.minute = tmv.tm_min;
  out.hour   = tmv.tm_hour;
  out.day    = tmv.tm_mday;
  out.month  = tmv.tm_mon + 1;
  out.year   = tmv.tm_year + 1900;
  return true;
}
// NO TOCAR



// AJ-SR04M
// ---------------------------------------------------------
float measureECHO() {
  delayMicroseconds(6);

  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);

  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  unsigned long duracion = pulseIn(ECHO_PIN, HIGH, 50000);

  if (duracion == 0) return -1;

  return duracion * 0.0343f / 2.0f;
}

int readDistance() {
  float averageDistance = 0.0f;
  float previousDistance = -1.0f;
  float validCount = 0;

  for (int i = 0; i < 5; i++) {

    float currentDistance = measureECHO();

    if (currentDistance <= 20.0f || currentDistance >= 700.0f) {
      continue;
    }

    if (previousDistance > 0.0f && fabsf(currentDistance - previousDistance) >= 10.0f) {
      continue;
    }

    averageDistance += currentDistance;
    validCount++;

    previousDistance = currentDistance;
  }

  if (validCount < 2) return -1;

  return (int)lroundf(averageDistance / validCount);
}

// Photoresistor
// ---------------------------------------------------------
float measurePhotoresistor() {
  
  delay(10);
  float luz = analogRead(PHOTO_PIN);

  return luz;
}

int readPhotoresistor() {
  float averageLightLevel = 0.0f;
  float previousLightLevel = -1.0f;
  int validCount = 0;

  for (int i = 0; i < 5; i++) {

    float currentLightLevel = measurePhotoresistor();
    Serial.printf("Luz instantanea: %d\n", currentLightLevel);

    if (currentLightLevel <= 0.0f) {
      continue;
    }

    if (previousLightLevel > 0.0f && fabsf(currentLightLevel - previousLightLevel) >= (previousLightLevel*0.2f)) {
      previousLightLevel = currentLightLevel;
      continue;
    }

    averageLightLevel += currentLightLevel;
    validCount++;

    previousLightLevel = currentLightLevel;
  }

  if (validCount < 2) return -1;

  return (int)lroundf(averageLightLevel / validCount);
}

// Sensor input to Measurement object
// ---------------------------------------------------------
Measurement readMeasurement(SuccessManager& status) {

    uint32_t currentTime = (uint32_t)time(nullptr);

    int distance = readDistance();
    int light = readPhotoresistor();

    status.SR04M_READ = (distance != -1);
    status.PHOTORESISTOR_READ = (light != -1);

    bool exposure = false;

    if (status.PHOTORESISTOR_READ) {
        exposure = (light > UMBRAL_LUZ);
    }

    bool error = !status.SR04M_READ || !status.PHOTORESISTOR_READ;

    Measurement measurement = {
        currentTime,
        distance,
        exposure,
        error
    };

    Serial.println("----------------------------");

    if (measurement.error_flag) {
        Serial.println("ERROR FLAG UP");
    }
      
    Serial.printf("AJ-SR04M: %d cm\n", distance);

    Serial.printf("Luz: %d\n", light);
    Serial.printf("%s\n", exposure ? "EXPUESTO" : "NO EXPUESTO");

    return measurement;
}



// WiFi
// ---------------------------------------------------------
bool conectarWiFi() {

  // Serial.printf("Conectando a WiFi \"%s\"...\n", WIFI_SSID);

  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long inicio = millis();

  while (WiFi.status() != WL_CONNECTED && millis() - inicio < INTERVALO_WIFI) {
    delay(100);
  //   Serial.print(".");
  }

  if (WiFi.status() == WL_CONNECTED) {
  //   Serial.println("\nWiFi conectado!");
    return true;
  }

  // Serial.println("\nTiempo de conexion agotado.");
  WiFi.disconnect(true);
  return false;
}



// Ubidots measurements upload
// ---------------------------------------------------------
bool ubidotsConnection(const Measurement &measurement){
  DateTime measurementDate;

  if(!timestampToGlobal(measurement.timestamp, measurementDate)){
    return false;
  };
  
  // Mandar atributos de measurementDate a ubidots
  // Mandar atributos de measurement a ubidots

  // Si se logro return true;

  return false;
}



// NO TOCAR
bool syncClock() {
  time_t before = time(nullptr);

  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTime(0, 0, "pool.ntp.org");

  unsigned long start = millis();
  while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED && millis() - start < 5000){
    delay(100);
  }
  if (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED) return false;

  if (before < VALID_EPOCH) {
    relativeOffset = (uint32_t)(time(nullptr) - before);
    offsetKnown = true;
  }
  return true;
}
// NO TOCAR


// ---------------------------------------------------------
void setup() {

  Serial.begin(115200);
  delay(500);

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(PHOTO_PIN, INPUT);

  pinMode(LED_SUCCESS, OUTPUT);
  pinMode(LED_SENSOR, OUTPUT);
  pinMode(LED_ERROR, OUTPUT);
  pinMode(LED_SRAM, OUTPUT);

  digitalWrite(LED_SUCCESS, LOW);
  digitalWrite(LED_SENSOR, LOW);
  digitalWrite(LED_ERROR, LOW);
  digitalWrite(LED_SRAM, LOW);

  analogReadResolution(12);

  Serial.println("\nESP32 WORKS");

  WiFi.mode(WIFI_STA);

  SuccessManager status_track;

  Measurement current_measurement;

  CircularQueue<Measurement, MAX_OFFLINE> current_queue(offlineStorage);

  
  // ---------------------------------------------------------

  // Sensor readings
  current_measurement = readMeasurement(status_track);
  status_track.QUEUE_SUCCESS = current_queue.enqueue(current_measurement);

  // Sensor transmission
  status_track.WIFI_CONNECTION = conectarWiFi();
  
  if (WiFi.status() == WL_CONNECTED) {
      syncClock();

      Measurement temp_measurement;
      while (!current_queue.isEmpty()) {
          current_queue.peek(temp_measurement);

          status_track.UBIDOTS_UPLOAD = ubidotsConnection(temp_measurement);

          if (status_track.UBIDOTS_UPLOAD) {
              current_queue.dequeue();
          } 
          else {
            break;
          }
      }
  }
  
  WiFi.mode(WIFI_OFF);

  userFeedback(status_track);

  rtc_gpio_init((gpio_num_t)TRIG_PIN);
  rtc_gpio_set_direction((gpio_num_t)TRIG_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level((gpio_num_t)TRIG_PIN, 0);
  rtc_gpio_hold_en((gpio_num_t)TRIG_PIN);

  esp_sleep_enable_timer_wakeup((uint64_t)DEEP_SLEEP_TIME_SEC * 1000000ULL);
  esp_deep_sleep_start();
}

// ---------------------------------------------------------
void loop() {

  // The loop doesnt run, as every time the ESP32 goes to sleep it reruns the setup.
  // The setup is our loop.
  
}
