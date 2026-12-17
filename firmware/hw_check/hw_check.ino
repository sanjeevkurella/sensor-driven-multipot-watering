// =====================================================================
//  STEP 1 - Hardware / reset diagnostic for the 4-pot ESP32 irrigation rig
//  Same pins as the main firmware. No Wi-Fi, no ML, no RTOS tasks.
//
//  What it does
//   * On every boot prints WHY the ESP32 restarted (power-on, BROWNOUT,
//     crash, watchdog...) and how many times it has booted (kept in flash).
//   * Prints the 4 soil readings every 2 s.
//   * Serial commands (115200 baud, line ending "Newline"):
//       p <n>   run pump n (1-4) for 3 s while sampling all sensors every 100 ms
//       t       test all 4 pumps one after another (5 s gap between them)
//       s       one snapshot: soil readings, free heap, boot count
//       r       reset the boot counter to 0
//  Lines starting with "DIAG," are easy to copy into a file or send to me.
// =====================================================================
#include <Arduino.h>
#include <Preferences.h>
#include "esp_system.h"

const int NUM = 4;
const int SOIL_PIN[NUM]  = {32, 33, 34, 35};
const int RELAY_PIN[NUM] = {25, 26, 27, 14};
const bool RELAY_ACTIVE_LOW = true;
const unsigned long PULSE_MS = 3000;

Preferences prefs;
uint32_t bootCount = 0;

void relay(int i, bool on) {
  digitalWrite(RELAY_PIN[i], (on ^ RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

int readSoil(int i) {                 // same 8-sample average as the main firmware
  long sum = 0;
  for (int k = 0; k < 8; k++) { sum += analogRead(SOIL_PIN[i]); delayMicroseconds(200); }
  return (int)(sum / 8);
}

const char *reasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "POWER_ON (normal: plugged in)";
    case ESP_RST_EXT:      return "EXTERNAL_PIN";
    case ESP_RST_SW:       return "SOFTWARE (upload / ESP.restart)";
    case ESP_RST_PANIC:    return "PANIC (firmware crash)";
    case ESP_RST_INT_WDT:  return "INTERRUPT_WATCHDOG";
    case ESP_RST_TASK_WDT: return "TASK_WATCHDOG";
    case ESP_RST_WDT:      return "OTHER_WATCHDOG";
    case ESP_RST_DEEPSLEEP:return "DEEP_SLEEP_WAKE";
    case ESP_RST_BROWNOUT: return "BROWNOUT (supply voltage dropped!)";
    case ESP_RST_SDIO:     return "SDIO";
    default:               return "UNKNOWN";
  }
}

void printSoil(const char *tag) {
  Serial.printf("DIAG,%lu,%s", millis(), tag);
  for (int i = 0; i < NUM; i++) Serial.printf(",%d", readSoil(i));
  Serial.println();
}

void pumpTest(int i) {
  Serial.printf("DIAG,%lu,PUMP_TEST_START,%d\n", millis(), i + 1);
  int minV[NUM], maxV[NUM];
  for (int k = 0; k < NUM; k++) { minV[k] = 4095; maxV[k] = 0; }
  relay(i, true);
  unsigned long t0 = millis();
  while (millis() - t0 < PULSE_MS) {
    for (int k = 0; k < NUM; k++) { int v = readSoil(k); if (v < minV[k]) minV[k] = v; if (v > maxV[k]) maxV[k] = v; }
    delay(100);
  }
  relay(i, false);
  Serial.printf("DIAG,%lu,PUMP_TEST_END,%d,heap=%u", millis(), i + 1, (unsigned)ESP.getFreeHeap());
  for (int k = 0; k < NUM; k++) Serial.printf(",S%d:%d-%d", k + 1, minV[k], maxV[k]);
  Serial.println();
  Serial.println("#   (if the board resets during a pump, the next boot will say BROWNOUT)");
}

void setup() {
  // relays OFF before the pins become outputs, so no pump twitches at boot
  for (int i = 0; i < NUM; i++) { digitalWrite(RELAY_PIN[i], RELAY_ACTIVE_LOW ? HIGH : LOW); pinMode(RELAY_PIN[i], OUTPUT); relay(i, false); }
  Serial.begin(115200);
  delay(300);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  prefs.begin("diag", false);
  bootCount = prefs.getUInt("boots", 0) + 1;
  prefs.putUInt("boots", bootCount);

  esp_reset_reason_t r = esp_reset_reason();
  Serial.println();
  Serial.println("# ===== STEP 1 hardware check =====");
  Serial.printf("DIAG,%lu,BOOT,count=%u,reason=%d,%s\n", millis(), bootCount, (int)r, reasonText(r));
  Serial.printf("DIAG,%lu,INFO,heap=%u,cpu_mhz=%u\n", millis(), (unsigned)ESP.getFreeHeap(), (unsigned)getCpuFrequencyMhz());
  Serial.println("# commands:  p <1-4>   t   s   r");
}

void handle(String c) {
  c.trim();
  if (c.length() == 0) return;
  if (c.charAt(0) == 'p') {
    int n = c.substring(1).toInt();
    if (n >= 1 && n <= NUM) pumpTest(n - 1); else Serial.println("# use: p 1 .. p 4");
  } else if (c == "t") {
    for (int i = 0; i < NUM; i++) { pumpTest(i); delay(5000); }
    Serial.printf("DIAG,%lu,ALL_PUMPS_DONE,boots=%u\n", millis(), bootCount);
  } else if (c == "s") {
    printSoil("SNAP");
    Serial.printf("DIAG,%lu,INFO,heap=%u,boots=%u\n", millis(), (unsigned)ESP.getFreeHeap(), bootCount);
  } else if (c == "r") {
    prefs.putUInt("boots", 0); bootCount = 0; Serial.println("# boot counter reset");
  } else {
    Serial.println("# commands:  p <1-4>   t   s   r");
  }
}

void loop() {
  static String buf;
  static unsigned long last = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { handle(buf); buf = ""; }
    else if (buf.length() < 20) buf += ch;
  }
  if (millis() - last >= 2000) { last = millis(); printSoil("SOIL"); }
  delay(10);
}
