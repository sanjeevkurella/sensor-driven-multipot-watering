// ============================================================================
//  4-Plant FreeRTOS Irrigation Controller (ESP32) -- logging + Wi-Fi dashboard + on-device ML advice
//  72-H COMPARISON VERSION (fw run72-v2: fixes extra startup timer pulse and missing final HOUR/DAY lines), built on test6-v1. All log line formats unchanged.
//   * Pots 1-2: sensor-threshold control (as before). Pots 3-4: fixed TIMER schedule (no sensing decision).
//   * Runs 72 h, then stops all pumps (END line).
//   * Dose limit is per 24 h (DAY line resets it), not per run.
//   * SOIL logged every 60 s per pot, but at full rate (every scan) around pump events and on DRY/WET changes.
//   * Hourly summary also saved to the ESP32's own flash (LittleFS): survives a laptop/USB failure.
//  New log lines:
//    TIMER_DUE  plant, pulses_planned, "event_no"
//    DAY        0, day_no, "pulses_p1;p2;p3;p4"           (every 24 h)
//    HOUR       0, hour_no, "pulses_p1..p4;minSoil_p1..p4;maxSoil_p1..p4;heap;largest"  (also written to flash)
//  Serial commands: d = dump flash summary, e = erase flash summary, s = status, c/x as in test6.
//  Keep health_model.h and watering_model.h in the same folder as this .ino.
//  Tools -> Partition Scheme -> Huge APP (3MB No OTA) is required.
//  Open the IP address printed in the log (LOG,...,WIFI,...) in a browser on the same Wi-Fi.
//
//  TEST_MODE 1 : pumps never auto-run. Prints raw ADC of all 4 sensors every 1 s.
//                Type 1, 2, 3 or 4 in Serial Monitor (115200) to run that pump
//                for PUMP_ON_MS -> use for sensor calibration and pump flow (mL).
//  TEST_MODE 0 : normal automatic irrigation for 8 h, then all pumps stop (END line). Every line starting with "LOG,"
//                is captured by plant_logger.py for the paper's results.
//
//  Log format:  LOG,<ms>,<event>,<plant>,<value>,<extra>
//    SOIL     plant, adc, DRY/WET          (every scan, every 500 ms)
//    QUEUED   plant, adc
//    SKIP     plant, adc                   (re-check found it wet)
//    PUMP_ON  plant, adc, queue_wait_ms
//    PUMP_OFF plant, adc_after, pump_ms
//    STATS    0, scan_period_max_ms,
//             "free_heap;sensor_stack;water_stack;web_stack;largest_free_block;min_free_heap"  (every 60 s)
//             (stack values = unused bytes; first four fields unchanged from earlier firmware)
//
//  Test 6 additions (dry-to-wet cycles):
//    BOOT          0, 0, firmware id and settings (first line after reset)
//    CYCLE_START   plant, cycle_no, "manual"           <- type "c <plant> <cycle>"  e.g.  c 3 2
//    WET_CONFIRMED plant, adc, "ms_since_last_pump_off;pulses_so_far"
//                  = first of WET_CONFIRM_N consecutive readings <= threshold after a pulse
//    CYCLE_DONE    plant, cycle_no, "pulses;ml;settled_adc;ms_start_to_wet"
//                  = logged when no pulse and no dry reading for SETTLE_MS after WET_CONFIRMED
//    CYCLE_ABORT   plant, cycle_no, "user"              <- type "x <plant>"  (cycle spoiled: cable moved etc.)
//  Serial commands (115200, newline):  c <plant> <cycle>   x <plant>   s (status)
//    WIFI     0, connect_time_ms, IP address of the dashboard
//    ML       plant, health(1-5), "water_ml;soil_pct;type;temp;hum;inference_us;reason"
// ============================================================================
#include <Arduino.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <WiFi.h>
#include <WebServer.h>
#include "esp_heap_caps.h"
#include <LittleFS.h>
bool fsOk = false;
#include "health_model.h"     // compact Random Forest: health score 1-5
#include "watering_model.h"   // compact Random Forest: watering volume (mL)

#define TEST_MODE 0          // <<< 1 = calibration / pump-flow test, 0 = experiment

// ---------- Configuration ----------
#define NUM_PLANTS 4
const int relayPins[NUM_PLANTS] = {25, 26, 27, 14};
const int soilPins[NUM_PLANTS]  = {32, 33, 34, 35};
// Measured in pots: wet soil ~1100-1270, dry soil ~3180-3310. HIGHER = DRIER.
// Plant is DRY when value > threshold. 2000 sits well between the two.
const int threshold[NUM_PLANTS] = {2000, 2000, 2000, 2000};

const unsigned long PUMP_ON_MS         = 3000;   // ~27 mL per service (measured flow 250 mL / 28 s)
const unsigned long COOLDOWN_MS        = 60000;  // 60 s for water to soak in before re-check
const unsigned long EXPERIMENT_MS      = 72UL * 60UL * 60UL * 1000UL; // auto-stop after 72 h
const int           MAX_DOSES          = 12;     // safety cap per plant PER 24 h (~320 mL)
const unsigned long SENSOR_INTERVAL_MS = 500;    // scan period
const int           ADC_SAMPLES        = 8;      // averaged per reading
const unsigned long STATS_INTERVAL_MS  = 60000;

// ---------- Test 6 (dry-to-wet cycles) ----------
#define FW_ID "run72-v2"
// ---------- 72 h comparison settings ----------
enum { MODE_THRESHOLD = 0, MODE_TIMER = 1 };
const int MODE[NUM_PLANTS] = {MODE_THRESHOLD, MODE_THRESHOLD, MODE_TIMER, MODE_TIMER};
const unsigned long TIMER_INTERVAL_MS = 12UL * 60UL * 60UL * 1000UL;  // timer pots watered every 12 h
const int           TIMER_PULSES      = 1;                            // pulses per timer event (60 s apart)
const unsigned long TIMER_FIRST_MS    = 60000;                        // first timer event 1 min after start
const unsigned long SOIL_LOG_MS       = 60000;                        // normal SOIL logging interval per pot
const unsigned long FAST_LOG_MS       = 180000;                       // full-rate logging for 3 min after a pulse
const unsigned long DAY_MS            = 24UL * 60UL * 60UL * 1000UL;
const unsigned long HOUR_MS           = 60UL * 60UL * 1000UL;
const unsigned long END_GRACE_MS      = 5000;   // final HOUR/DAY summaries print before END
const int           WET_CONFIRM_N = 5;                // 5 readings x 500 ms = 2.5 s below threshold
const unsigned long SETTLE_MS     = 120000;           // cycle done after 2 min wet with no pulse
// Measured mL per 3 s pulse for each pump: replace with your cup measurements (mean of 3)
const float PULSE_ML[NUM_PLANTS]  = {26.8f, 26.8f, 26.8f, 26.8f};

// ---------- Wi-Fi (web dashboard) ----------
#define WEB_ENABLED 1                       // 0 = run without Wi-Fi
const char *WIFI_SSID = "YOUR_WIFI_SSID";          // your network name
const char *WIFI_PASS = "YOUR_WIFI_PASSWORD";       // your network password
const unsigned long WIFI_TIMEOUT_MS = 20000; // irrigation never waits for Wi-Fi

#define RELAY_ON  LOW   // active-LOW relay module
#define RELAY_OFF HIGH

// ---------- RTOS objects and shared state ----------
QueueHandle_t     plantQueue;
SemaphoreHandle_t serialMutex;      // stops the two tasks garbling Serial output
SemaphoreHandle_t adcMutex;         // FIX: ADC is shared by both tasks; reads must not overlap
portMUX_TYPE      stateMux = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t      sensorHandle = NULL, wateringHandle = NULL, webHandle = NULL;
WebServer         server(80);

bool          plantQueued[NUM_PLANTS]     = {false};
bool          hasBeenServiced[NUM_PLANTS] = {false};
unsigned long lastServiceTime[NUM_PLANTS] = {0};
unsigned long queuedAt[NUM_PLANTS]        = {0};
int           doseCount[NUM_PLANTS]       = {0};
volatile unsigned long maxScanPeriod      = 0;
volatile bool experimentOver              = false;
int           lastSoil[NUM_PLANTS]        = {0};      // latest reading, for the dashboard
// 72 h run bookkeeping (protected by stateMux)
unsigned long lastSoilLog[NUM_PLANTS]     = {0};
bool          lastWasDry[NUM_PLANTS]      = {false};
bool          soilLogged[NUM_PLANTS]      = {false};
unsigned long nextTimerMs[NUM_PLANTS]     = {0};
int           timerPending[NUM_PLANTS]    = {0};      // pulses still to give for the current timer event
int           timerEventNo[NUM_PLANTS]    = {0};
int           dayPulses[NUM_PLANTS]       = {0};
int           hourPulses[NUM_PLANTS]      = {0};
int           hourMin[NUM_PLANTS]         = {4095, 4095, 4095, 4095};
int           hourMax[NUM_PLANTS]         = {0};
volatile bool hourReady                   = false;   // loop() writes the summary to flash
char          hourLine[200];
bool          pumpOn[NUM_PLANTS]          = {false};  // pump state, for the dashboard

// Test 6 cycle state (protected by stateMux)
bool          cycleActive[NUM_PLANTS]     = {false};
int           cycleNo[NUM_PLANTS]         = {0};
unsigned long cycleStartMs[NUM_PLANTS]    = {0};
int           cyclePulses[NUM_PLANTS]     = {0};
unsigned long lastPumpOffMs[NUM_PLANTS]   = {0};
int           wetRun[NUM_PLANTS]          = {0};      // consecutive wet readings since last pulse
int           wetRunFirstAdc[NUM_PLANTS]  = {0};
unsigned long wetRunFirstMs[NUM_PLANTS]   = {0};
bool          wetConfirmed[NUM_PLANTS]    = {false};
unsigned long wetConfirmedMs[NUM_PLANTS]  = {0};

// ---------- ML advice settings (entered by the user on the /settings page) ----------
// Model inputs: plant type (0 Aloe Vera, 1 Money Plant, 2 Snake Plant, 3 Spider Plant),
// room temperature (C), relative humidity (%), soil moisture (%).
const char *PLANT_NAMES[4] = {"Aloe Vera", "Money Plant", "Snake Plant", "Spider Plant"};
const char *HEALTH_NAMES[6] = {"-", "Critical", "Poor", "Fair", "Good", "Excellent"};
const int   ADC_WET = 1100, ADC_DRY = 3300;          // in-pot calibration (higher = drier)
const float SM_MIN = 3.0f, SM_MAX = 70.0f;           // soil-moisture range of the training data
const float PUMP_ML_PER_S = 8.93f;                   // measured: 250 mL in 28 s
float roomTempC = 28.0f, roomHumPct = 60.0f;
int   plantType[NUM_PLANTS] = {1, 1, 1, 1};          // all Money Plant by default
bool  envSet = false;                                // true once the user has saved room conditions
struct MlResult { uint8_t health; float waterMl; float soilPct; unsigned long us; };  // defined before any function (Arduino IDE)

// Dashboard snapshot type (defined here, before any function, for the Arduino IDE)
struct Snapshot { int soil[NUM_PLANTS]; bool pump[NUM_PLANTS]; bool queued[NUM_PLANTS]; int doses[NUM_PLANTS]; unsigned long coolLeft[NUM_PLANTS]; };

// ---------- Helpers ----------
int readSoil(int plant) {
  long sum = 0;
  bool locked = adcMutex && xSemaphoreTake(adcMutex, portMAX_DELAY) == pdTRUE;
  for (int k = 0; k < ADC_SAMPLES; k++) {
    sum += analogRead(soilPins[plant]);
    delayMicroseconds(200);
  }
  if (locked) xSemaphoreGive(adcMutex);
  return sum / ADC_SAMPLES;
}

void logLine(const char *event, int plant, long value, const char *extra) {
  if (xSemaphoreTake(serialMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    Serial.printf("LOG,%lu,%s,%d,%ld,%s\n", millis(), event, plant, value, extra);
    xSemaphoreGive(serialMutex);
  }
}

// ---------- Test 6: cycle tracking (called by the sensor task after every reading) ----------
void trackCycle(int i, int value, bool isDry) {
  bool logWet = false, logDone = false;
  int wetAdc = 0, pulses = 0, cyc = 0;
  unsigned long sinceOff = 0, startToWet = 0, now = millis();
  portENTER_CRITICAL(&stateMux);
  if (cycleActive[i] && cyclePulses[i] > 0 && !pumpOn[i]) {
    if (isDry) {                                   // dry again (or still dry): wait for next pulse
      wetRun[i] = 0;
      if (wetConfirmed[i]) wetConfirmed[i] = false; // will need to re-confirm
    } else {
      if (wetRun[i] == 0) { wetRunFirstAdc[i] = value; wetRunFirstMs[i] = now; }
      wetRun[i]++;
      if (!wetConfirmed[i] && wetRun[i] >= WET_CONFIRM_N) {
        wetConfirmed[i] = true;
        wetConfirmedMs[i] = wetRunFirstMs[i];
        logWet = true;
        wetAdc = wetRunFirstAdc[i];
        sinceOff = wetRunFirstMs[i] - lastPumpOffMs[i];
        pulses = cyclePulses[i];
      }
      if (wetConfirmed[i] && !plantQueued[i] &&
          (unsigned long)(now - wetConfirmedMs[i]) >= SETTLE_MS &&
          (unsigned long)(now - lastPumpOffMs[i]) >= SETTLE_MS) {
        logDone = true;
        cyc = cycleNo[i]; pulses = cyclePulses[i];
        startToWet = wetConfirmedMs[i] - cycleStartMs[i];
        cycleActive[i] = false;
      }
    }
  }
  portEXIT_CRITICAL(&stateMux);

  char extra[64];
  if (logWet) {
    snprintf(extra, sizeof(extra), "%lu;%d", sinceOff, pulses);
    logLine("WET_CONFIRMED", i + 1, wetAdc, extra);
  }
  if (logDone) {
    snprintf(extra, sizeof(extra), "%d;%.1f;%d;%lu", pulses, pulses * PULSE_ML[i], value, startToWet);
    logLine("CYCLE_DONE", i + 1, cyc, extra);
  }
}

// ---------- Sensor monitoring task ----------
void sensorTask(void *parameter) {
  unsigned long lastScan = 0, lastStats = 0;
  while (true) {
    if (!experimentOver && millis() >= EXPERIMENT_MS + END_GRACE_MS) {
      experimentOver = true;
      for (int i = 0; i < NUM_PLANTS; i++) digitalWrite(relayPins[i], RELAY_OFF);
      logLine("END", 0, millis(), "72h complete - press Ctrl+C on PC");
    }
    if (experimentOver) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }

    unsigned long start = millis();
    if (lastScan) {
      unsigned long period = start - lastScan;
      if (period > maxScanPeriod) maxScanPeriod = period;
    }
    lastScan = start;

    for (int i = 0; i < NUM_PLANTS; i++) {
      int value = readSoil(i);
      bool isDry = value > threshold[i];
      unsigned long now = millis();
      bool logIt;
      portENTER_CRITICAL(&stateMux);
      lastSoil[i] = value;
      if (value < hourMin[i]) hourMin[i] = value;
      if (value > hourMax[i]) hourMax[i] = value;
      bool fast = pumpOn[i] || plantQueued[i] || timerPending[i] > 0 ||
                  (hasBeenServiced[i] && (unsigned long)(now - lastPumpOffMs[i]) < FAST_LOG_MS) || cycleActive[i];
      logIt = !soilLogged[i] || fast || isDry != lastWasDry[i] ||
              (unsigned long)(now - lastSoilLog[i]) >= SOIL_LOG_MS;
      if (logIt) { lastSoilLog[i] = now; soilLogged[i] = true; }
      lastWasDry[i] = isDry;
      portEXIT_CRITICAL(&stateMux);
      if (logIt) logLine("SOIL", i + 1, value, isDry ? "DRY" : "WET");
      trackCycle(i, value, isDry);

      bool eligible = false;
      bool timerReq = false;
      portENTER_CRITICAL(&stateMux);
      bool cooldownComplete = !hasBeenServiced[i] ||
                              (unsigned long)(now - lastServiceTime[i]) >= COOLDOWN_MS;
      if (MODE[i] == MODE_TIMER) {
        if (timerPending[i] == 0 && (long)(now - nextTimerMs[i]) >= 0 && now < EXPERIMENT_MS) {   // timer event due
          timerPending[i] = TIMER_PULSES;
          timerEventNo[i]++;
          nextTimerMs[i] += TIMER_INTERVAL_MS;
          timerReq = true;                                                  // logged below
        }
        if (timerPending[i] > 0 && !plantQueued[i] && cooldownComplete) {
          plantQueued[i] = true; queuedAt[i] = now; eligible = true;
        }
      } else if (isDry && !plantQueued[i] && cooldownComplete) {
        plantQueued[i] = true;
        queuedAt[i] = now;
        eligible = true;
      }
      int evNo = timerEventNo[i];
      portEXIT_CRITICAL(&stateMux);
      if (timerReq) { char ev[12]; snprintf(ev, sizeof(ev), "%d", evNo); logLine("TIMER_DUE", i + 1, TIMER_PULSES, ev); }

      if (eligible) {
        int idx = (MODE[i] == MODE_TIMER) ? i + 100 : i;   // +100 marks a timer request
        if (xQueueSend(plantQueue, &idx, 0) == pdPASS) {
          logLine("QUEUED", i + 1, value, "");
        } else {
          portENTER_CRITICAL(&stateMux);
          plantQueued[i] = false;
          portEXIT_CRITICAL(&stateMux);
        }
      }
    }

    {   // ---- daily dose reset and hourly summary ----
      static unsigned long lastDay = 0, lastHour = 0;
      static int dayNo = 0, hourNo = 0;
      unsigned long now = millis();
      if (now - lastHour >= HOUR_MS) {
        lastHour += HOUR_MS; hourNo++;
        portENTER_CRITICAL(&stateMux);
        int hp[NUM_PLANTS], mn[NUM_PLANTS], mx[NUM_PLANTS];
        for (int i = 0; i < NUM_PLANTS; i++) { hp[i] = hourPulses[i]; mn[i] = hourMin[i]; mx[i] = hourMax[i];
                                               hourPulses[i] = 0; hourMin[i] = 4095; hourMax[i] = 0; }
        portEXIT_CRITICAL(&stateMux);
        char ex[160];
        snprintf(ex, sizeof(ex), "%d;%d;%d;%d;%d;%d;%d;%d;%d;%d;%d;%d;%u;%u",
                 hp[0], hp[1], hp[2], hp[3], mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3],
                 (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        logLine("HOUR", 0, hourNo, ex);
        if (!hourReady) { snprintf(hourLine, sizeof(hourLine), "%lu,HOUR,%d,%s\n", now, hourNo, ex); hourReady = true; }
      }
      if (now - lastDay >= DAY_MS) {
        lastDay += DAY_MS; dayNo++;
        int dp[NUM_PLANTS];
        portENTER_CRITICAL(&stateMux);
        for (int i = 0; i < NUM_PLANTS; i++) { dp[i] = dayPulses[i]; dayPulses[i] = 0; doseCount[i] = 0; }
        portEXIT_CRITICAL(&stateMux);
        char ex[48];
        snprintf(ex, sizeof(ex), "%d;%d;%d;%d", dp[0], dp[1], dp[2], dp[3]);
        logLine("DAY", 0, dayNo, ex);
      }
    }

    if (millis() - lastStats >= STATS_INTERVAL_MS) {
      lastStats = millis();
      char extra[80];
      snprintf(extra, sizeof(extra), "%u;%u;%u;%u;%u;%u",
               (unsigned)ESP.getFreeHeap(),
               (unsigned)uxTaskGetStackHighWaterMark(sensorHandle),
               (unsigned)uxTaskGetStackHighWaterMark(wateringHandle),
               webHandle ? (unsigned)uxTaskGetStackHighWaterMark(webHandle) : 0u,
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
               (unsigned)ESP.getMinFreeHeap());
      logLine("STATS", 0, maxScanPeriod, extra);
      maxScanPeriod = 0;
    }

    vTaskDelay(pdMS_TO_TICKS(SENSOR_INTERVAL_MS));
  }
}

// ---------- Watering service task ----------
void wateringTask(void *parameter) {
  int p;
  char extra[24];
  while (true) {
    if (xQueueReceive(plantQueue, &p, portMAX_DELAY) != pdPASS) continue;
    bool timerReq = p >= 100;
    if (timerReq) p -= 100;

    if (experimentOver) continue;
    int value = readSoil(p);
    if (!timerReq && value <= threshold[p]) {    // re-check before watering (threshold pots only)
      logLine("SKIP", p + 1, value, "");
      portENTER_CRITICAL(&stateMux);
      plantQueued[p] = false;
      portEXIT_CRITICAL(&stateMux);
      continue;
    }

    if (doseCount[p] >= MAX_DOSES) {             // safety cap reached
      logLine("LIMIT", p + 1, value, "max doses reached - pump locked");
      portENTER_CRITICAL(&stateMux);
      timerPending[p] = 0;
      lastServiceTime[p] = millis();            // re-check only after cooldown
      hasBeenServiced[p] = true;
      plantQueued[p] = false;
      portEXIT_CRITICAL(&stateMux);
      continue;
    }
    doseCount[p]++;
    portENTER_CRITICAL(&stateMux);
    dayPulses[p]++; hourPulses[p]++;
    if (timerReq && timerPending[p] > 0) timerPending[p]--;
    if (cycleActive[p]) cyclePulses[p]++;
    wetRun[p] = 0; wetConfirmed[p] = false;
    portEXIT_CRITICAL(&stateMux);

    unsigned long waitMs = millis() - queuedAt[p];
    snprintf(extra, sizeof(extra), "%lu", waitMs);
    logLine("PUMP_ON", p + 1, value, extra);

    unsigned long t0 = millis();
    digitalWrite(relayPins[p], RELAY_ON);
    portENTER_CRITICAL(&stateMux); pumpOn[p] = true; portEXIT_CRITICAL(&stateMux);
    vTaskDelay(pdMS_TO_TICKS(PUMP_ON_MS));
    digitalWrite(relayPins[p], RELAY_OFF);
    portENTER_CRITICAL(&stateMux); pumpOn[p] = false; portEXIT_CRITICAL(&stateMux);
    unsigned long pumpMs = millis() - t0;

    portENTER_CRITICAL(&stateMux);
    lastServiceTime[p] = millis();
    lastPumpOffMs[p] = millis();
    hasBeenServiced[p] = true;
    plantQueued[p] = false;
    portEXIT_CRITICAL(&stateMux);

    snprintf(extra, sizeof(extra), "%lu", pumpMs);
    logLine("PUMP_OFF", p + 1, readSoil(p), extra);
  }
}

// ---------- Web dashboard ----------

Snapshot takeSnapshot() {                       // copy shared state quickly, build HTML outside the lock
  Snapshot s; unsigned long now = millis();
  portENTER_CRITICAL(&stateMux);
  for (int i = 0; i < NUM_PLANTS; i++) {
    s.soil[i] = lastSoil[i]; s.pump[i] = pumpOn[i]; s.queued[i] = plantQueued[i]; s.doses[i] = doseCount[i];
    unsigned long el = now - lastServiceTime[i];
    s.coolLeft[i] = (hasBeenServiced[i] && el < COOLDOWN_MS) ? (COOLDOWN_MS - el) / 1000 : 0;
  }
  portEXIT_CRITICAL(&stateMux);
  return s;
}

// Raw ADC -> soil moisture %, mapped linearly onto the training range (wet -> 70 %, dry -> 3 %).
float soilPercent(int adc) {
  float f = (float)(ADC_DRY - adc) / (float)(ADC_DRY - ADC_WET);
  if (f < 0) f = 0; if (f > 1) f = 1;
  return SM_MIN + f * (SM_MAX - SM_MIN);
}

MlResult runModels(int plant, int adc) {        // runs both compact models on the ESP32
  float t, h; int type;
  portENTER_CRITICAL(&stateMux); t = roomTempC; h = roomHumPct; type = plantType[plant]; portEXIT_CRITICAL(&stateMux);
  MlResult r; r.soilPct = soilPercent(adc);
  float x[4] = {(float)type, t, h, r.soilPct};
  unsigned long t0 = micros();
  r.health = health_model_predict(x);
  r.waterMl = watering_model_predict(x);
  r.us = micros() - t0;
  return r;
}

void logMl(const char *why) {                    // record the advice in the serial log
  Snapshot s = takeSnapshot();
  for (int i = 0; i < NUM_PLANTS; i++) {
    MlResult r = runModels(i, s.soil[i]);
    char extra[96];
    snprintf(extra, sizeof(extra), "%.0f;%.1f;%d;%.1f;%.1f;%lu;%s", r.waterMl, r.soilPct, plantType[i], roomTempC, roomHumPct, r.us, why);
    logLine("ML", i + 1, r.health, extra);
  }
}

String pageHead(const char *title, bool refresh) {
  String p = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>";
  if (refresh) p += "<meta http-equiv='refresh' content='2'>";
  p += "<title>" + String(title) + "</title><style>";
  p += "body{font-family:Arial;background:#111;color:#fff;text-align:center;margin:0;padding:12px}";
  p += ".card{display:inline-block;background:#222;margin:8px;padding:14px;border-radius:14px;width:200px;vertical-align:top}";
  p += ".on{color:lime;font-weight:bold}.off{color:#f55;font-weight:bold}.dry{color:orange;font-weight:bold}.wet{color:cyan;font-weight:bold}";
  p += ".ml{background:#1b2a3a;border-radius:10px;padding:6px;margin-top:8px}.h1{color:#f44}.h2{color:orange}.h3{color:#ff0}.h4{color:#9f9}.h5{color:lime}";
  p += "a{color:#8cf}small{color:#aaa}input,select{font-size:16px;margin:4px;padding:4px;width:150px}";
  p += "button{font-size:16px;padding:8px 20px;margin-top:10px}</style></head><body>";
  return p;
}

void handleRoot() {
  Snapshot s = takeSnapshot();
  String page = pageHead("Smart Irrigation", true);
  page.reserve(6000);
  page += "<h1>Smart Irrigation System</h1>";
  page += "<small>Uptime " + String(millis() / 1000) + " s &middot; dry threshold " + String(threshold[0]) + " (higher = drier) &middot; refresh 2 s</small><br>";
  if (envSet) page += "<p><small>Room: " + String(roomTempC, 1) + " &deg;C, " + String(roomHumPct, 0) + " % RH &middot; <a href='/settings'>change</a></small></p>";
  else page += "<p><a href='/settings'>Enter room temperature, humidity and plant types for ML advice</a></p>";
  for (int i = 0; i < NUM_PLANTS; i++) {
    bool dry = s.soil[i] > threshold[i];
    page += "<div class='card'><h2>Plant " + String(i + 1) + "</h2><small>" + String(PLANT_NAMES[plantType[i]]) + "</small>";
    page += "<p>Soil value: " + String(s.soil[i]) + "</p>";
    page += dry ? "<p class='dry'>Soil: DRY</p>" : "<p class='wet'>Soil: WET</p>";
    page += s.pump[i] ? "<p class='on'>Pump ON</p>" : "<p class='off'>Pump OFF</p>";
    if (s.queued[i]) page += "<p>Waiting in queue</p>";
    if (s.coolLeft[i] > 0) page += "<p>Cooldown: " + String(s.coolLeft[i]) + " s</p>";
    page += "<small>Doses used: " + String(s.doses[i]) + " / " + String(MAX_DOSES) + "</small>";
    if (envSet) {
      MlResult r = runModels(i, s.soil[i]);
      page += "<div class='ml'><small>ML advice (on-device)</small>";
      page += "<p class='h" + String(r.health) + "'>Health: " + String(r.health) + " - " + String(HEALTH_NAMES[r.health]) + "</p>";
      page += "<p>Water: " + String(r.waterMl, 0) + " mL<br><small>(about " + String(r.waterMl / PUMP_ML_PER_S, 1) + " s of pumping)</small></p>";
      page += "<small>est. soil moisture " + String(r.soilPct, 0) + " % &middot; " + String(r.us) + " &micro;s</small></div>";
    }
    page += "</div>";
  }
  page += "<p><small>ML advice is indicative; watering is controlled by the threshold logic.</small></p></body></html>";
  server.send(200, "text/html", page);
}

void handleSettings() {
  if (server.hasArg("t") && server.hasArg("h")) {          // form submitted
    float t = server.arg("t").toFloat(), h = server.arg("h").toFloat();
    if (t < 0 || t > 50 || h < 0 || h > 100) { server.send(400, "text/plain", "Temperature must be 0-50 C and humidity 0-100 %"); return; }
    int types[NUM_PLANTS];
    for (int i = 0; i < NUM_PLANTS; i++) {
      String k = "p" + String(i + 1);
      int v = server.hasArg(k) ? server.arg(k).toInt() : plantType[i];
      types[i] = (v >= 0 && v <= 3) ? v : plantType[i];
    }
    portENTER_CRITICAL(&stateMux);
    roomTempC = t; roomHumPct = h; envSet = true;
    for (int i = 0; i < NUM_PLANTS; i++) plantType[i] = types[i];
    portEXIT_CRITICAL(&stateMux);
    logMl("user");
    server.sendHeader("Location", "/"); server.send(303, "text/plain", "");
    return;
  }
  String page = pageHead("Room settings", false);
  page += "<h1>Room conditions for ML advice</h1><form action='/settings' method='get'>";
  page += "<p>Room temperature (&deg;C)<br><input name='t' type='number' step='0.1' value='" + String(roomTempC, 1) + "'></p>";
  page += "<p>Relative humidity (%)<br><input name='h' type='number' step='1' value='" + String(roomHumPct, 0) + "'></p>";
  for (int i = 0; i < NUM_PLANTS; i++) {
    page += "<p>Plant " + String(i + 1) + "<br><select name='p" + String(i + 1) + "'>";
    for (int k = 0; k < 4; k++) page += "<option value='" + String(k) + "'" + (plantType[i] == k ? " selected" : "") + ">" + String(PLANT_NAMES[k]) + "</option>";
    page += "</select></p>";
  }
  page += "<button type='submit'>Save</button></form>";
  page += "<p><small>The models were trained for 18-40 &deg;C and 24-84 % RH.</small></p><p><a href='/'>Back to dashboard</a></p></body></html>";
  server.send(200, "text/html", page);
}

void handleData() {                              // machine-readable status
  Snapshot s = takeSnapshot();
  String j = "{\"uptime_s\":" + String(millis() / 1000) + ",\"room_c\":" + String(roomTempC, 1) + ",\"room_rh\":" + String(roomHumPct, 0) + ",\"plants\":[";
  for (int i = 0; i < NUM_PLANTS; i++) {
    if (i) j += ",";
    j += "{\"id\":" + String(i + 1) + ",\"type\":" + String(plantType[i]) + ",\"adc\":" + String(s.soil[i]) + ",\"dry\":" + String(s.soil[i] > threshold[i] ? "true" : "false")
       + ",\"pump\":" + String(s.pump[i] ? "true" : "false") + ",\"doses\":" + String(s.doses[i]) + ",\"cooldown_s\":" + String(s.coolLeft[i]);
    if (envSet) {
      MlResult r = runModels(i, s.soil[i]);
      j += ",\"health\":" + String(r.health) + ",\"water_ml\":" + String(r.waterMl, 1) + ",\"soil_pct\":" + String(r.soilPct, 1) + ",\"ml_us\":" + String(r.us);
    }
    j += "}";
  }
  j += "]}";
  server.send(200, "application/json", j);
}

void webTask(void *parameter) {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_TIMEOUT_MS) vTaskDelay(pdMS_TO_TICKS(250));
  bool started = false;
  unsigned long lastTry = millis(), lastMl = millis();
  while (true) {
    if (envSet && millis() - lastMl >= 60000) { lastMl = millis(); logMl("periodic"); }   // ML advice logged every minute
    if (WiFi.status() == WL_CONNECTED) {
      if (!started) {
        server.on("/", handleRoot);
        server.on("/settings", handleSettings);
        server.on("/data", handleData);
        server.begin();
        started = true;
        logLine("WIFI", 0, millis() - t0, WiFi.localIP().toString().c_str());
      }
      server.handleClient();
      vTaskDelay(pdMS_TO_TICKS(10));
    } else {
      if (millis() - lastTry > 30000) {           // retry quietly; irrigation keeps running
        lastTry = millis();
        logLine("WIFI_RETRY", 0, 0, "");
        WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS);
      }
      vTaskDelay(pdMS_TO_TICKS(500));
    }
  }
}

// ---------- Test mode (calibration + pump flow) ----------
void runTestMode() {
  Serial.println("TEST MODE: raw ADC every 1 s. Type 1-4 to run that pump.");
  Serial.println("Calibration: note each sensor in DRY AIR, then in a glass of WATER.");
  unsigned long last = 0;
  while (true) {
    if (Serial.available()) {
      char c = Serial.read();
      if (c >= '1' && c <= '0' + NUM_PLANTS) {
        int p = c - '1';
        Serial.printf(">> Pump %d ON for %lu ms\n", p + 1, PUMP_ON_MS);
        digitalWrite(relayPins[p], RELAY_ON);
        delay(PUMP_ON_MS);
        digitalWrite(relayPins[p], RELAY_OFF);
        Serial.printf(">> Pump %d OFF\n", p + 1);
      }
    }
    if (millis() - last >= 1000) {
      last = millis();
      Serial.printf("S1=%4d  S2=%4d  S3=%4d  S4=%4d\n",
                    readSoil(0), readSoil(1), readSoil(2), readSoil(3));
    }
  }
}

// ---------- Setup ----------
void setup() {
  Serial.begin(115200);
  analogReadResolution(12);                       // 0-4095
  analogSetAttenuation(ADC_11db);                 // full 0-3.3 V range
  for (int i = 0; i < NUM_PLANTS; i++) {
    pinMode(relayPins[i], OUTPUT);
    digitalWrite(relayPins[i], RELAY_OFF);
  }
  delay(500);

#if TEST_MODE
  runTestMode();
#endif

  plantQueue  = xQueueCreate(NUM_PLANTS, sizeof(int));
  serialMutex = xSemaphoreCreateMutex();
  adcMutex    = xSemaphoreCreateMutex();
  if (!plantQueue || !serialMutex || !adcMutex) {
    Serial.println("ERROR: RTOS object creation failed");
    while (true) delay(1000);
  }

  for (int i = 0; i < NUM_PLANTS; i++) nextTimerMs[i] = millis() + TIMER_FIRST_MS;  // before tasks start
  BaseType_t ok1 = xTaskCreate(sensorTask,   "SensorTask",   4096, NULL, 1, &sensorHandle);
  BaseType_t ok2 = xTaskCreate(wateringTask, "WateringTask", 4096, NULL, 2, &wateringHandle);
  if (ok1 != pdPASS || ok2 != pdPASS) {
    Serial.println("ERROR: task creation failed");
    for (int i = 0; i < NUM_PLANTS; i++) digitalWrite(relayPins[i], RELAY_OFF);
    while (true) delay(1000);
  }
#if WEB_ENABLED
  // Web dashboard on core 0 with the Wi-Fi stack; lowest priority so it never delays irrigation.
  if (xTaskCreatePinnedToCore(webTask, "WebTask", 8192, NULL, 1, &webHandle, 0) != pdPASS)
    Serial.println("WARNING: web task not started (irrigation continues)");
#endif
  Serial.println("4-Plant RTOS Irrigation Started");
  fsOk = LittleFS.begin(true);
  if (!fsOk) Serial.println("# WARNING: LittleFS not available - flash summary disabled");
  {
    char cfg[200];
    snprintf(cfg, sizeof(cfg), "fw=%s;thr=%d;pulse_ms=%lu;cool_ms=%lu;wet_n=%d;settle_ms=%lu;mode=%c%c%c%c;timer_h=%lu;timer_pulses=%d;soil_log_s=%lu;run_h=%lu",
             FW_ID, threshold[0], PUMP_ON_MS, COOLDOWN_MS, WET_CONFIRM_N, SETTLE_MS,
             MODE[0] ? 'T' : 'S', MODE[1] ? 'T' : 'S', MODE[2] ? 'T' : 'S', MODE[3] ? 'T' : 'S',
             TIMER_INTERVAL_MS / 3600000UL, TIMER_PULSES, SOIL_LOG_MS / 1000UL, EXPERIMENT_MS / 3600000UL);
    logLine("BOOT", 0, 0, cfg);
  }
}

// ---------- Serial commands for Test 6 (runs in the Arduino loop task) ----------
void handleCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;
  char c = cmd.charAt(0);
  int plant = 0, cyc = 0;
  int n = sscanf(cmd.c_str() + 1, "%d %d", &plant, &cyc);
  if (c == 'c' && n == 2 && plant >= 1 && plant <= NUM_PLANTS && cyc >= 1) {
    int i = plant - 1;
    portENTER_CRITICAL(&stateMux);
    cycleActive[i] = true; cycleNo[i] = cyc; cycleStartMs[i] = millis();
    cyclePulses[i] = 0; wetRun[i] = 0; wetConfirmed[i] = false;
    doseCount[i] = 0;                 // fresh dose limit for each cycle (no reset needed)
    hasBeenServiced[i] = false;       // new dry pot: no cooldown carried over
    portEXIT_CRITICAL(&stateMux);
    logLine("CYCLE_START", plant, cyc, "manual");
  } else if (c == 'x' && n >= 1 && plant >= 1 && plant <= NUM_PLANTS) {
    int i = plant - 1;
    portENTER_CRITICAL(&stateMux);
    cyc = cycleNo[i]; bool was = cycleActive[i]; cycleActive[i] = false;
    portEXIT_CRITICAL(&stateMux);
    if (was) logLine("CYCLE_ABORT", plant, cyc, "user");
    else logLine("CMD_ERROR", plant, 0, "no active cycle on that plant");
  } else if (c == 'd') {
    if (xSemaphoreTake(serialMutex, pdMS_TO_TICKS(2000)) != pdTRUE) return;
    Serial.println("# ---- flash summary (/summary.csv) ----");
    File f = fsOk ? LittleFS.open("/summary.csv", FILE_READ) : File();
    if (f) { while (f.available()) Serial.write(f.read()); f.close(); }
    Serial.println("# ---- end ----");
    xSemaphoreGive(serialMutex);
  } else if (c == 'e') {
    if (fsOk) LittleFS.remove("/summary.csv");
    logLine("FLASH_ERASED", 0, 0, "summary.csv");
  } else if (c == 's') {
    if (xSemaphoreTake(serialMutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    for (int i = 0; i < NUM_PLANTS; i++)
      Serial.printf("# plant %d: soil=%d cycle=%s no=%d pulses=%d wet=%s doses=%d\n", i + 1, lastSoil[i],
                    cycleActive[i] ? "ACTIVE" : "idle", cycleNo[i], cyclePulses[i],
                    wetConfirmed[i] ? "yes" : "no", doseCount[i]);
    xSemaphoreGive(serialMutex);
  } else {
    logLine("CMD_ERROR", 0, 0, "use: c <plant> <cycle> | x <plant> | s | d | e");
  }
}

void loop() {
  static String buf;
  if (hourReady && fsOk) {
    File f = LittleFS.open("/summary.csv", FILE_APPEND);
    if (f) { f.print(hourLine); f.close(); }
    hourReady = false;
  } else if (hourReady) hourReady = false;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { if (buf.length()) { handleCommand(buf); buf = ""; } }
    else if (buf.length() < 32) buf += ch;
  }
  vTaskDelay(pdMS_TO_TICKS(50));
}
