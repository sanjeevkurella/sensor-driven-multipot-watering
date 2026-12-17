// TinyML benchmark on ESP32: health-score classifier + watering-amount regressor.
// If upload says "sketch too big": Tools -> Partition Scheme -> "Huge APP (3MB No OTA)".
// Also note the "Sketch uses ... bytes" line from the Arduino IDE compile output.
#include <Arduino.h>
#include "health_model.h"
#include "watering_model.h"

// Held-out test samples: plant, temp C, humidity %, soil moisture %, true label
const float HT[20][5] = {
  {2.0f, 39.7f, 26.5f, 26.4f, 1},
  {1.0f, 37.9f, 41.2f, 15.4f, 1},
  {2.0f, 39.7f, 25.9f, 26.8f, 1},
  {2.0f, 39.7f, 68.5f, 25.2f, 1},
  {2.0f, 36.4f, 56.3f, 26.1f, 2},
  {0.0f, 36.3f, 28.5f, 39.0f, 2},
  {2.0f, 18.3f, 44.6f, 24.2f, 2},
  {0.0f, 20.6f, 26.0f, 25.3f, 2},
  {3.0f, 24.5f, 67.6f, 21.3f, 3},
  {0.0f, 35.2f, 27.5f, 24.6f, 3},
  {2.0f, 35.6f, 69.7f, 5.8f, 3},
  {1.0f, 23.7f, 37.7f, 43.7f, 3},
  {0.0f, 24.9f, 69.6f, 10.6f, 4},
  {0.0f, 21.8f, 41.8f, 7.8f, 4},
  {2.0f, 25.7f, 66.3f, 5.3f, 4},
  {2.0f, 26.4f, 34.9f, 14.9f, 4},
  {1.0f, 22.4f, 67.7f, 59.6f, 5},
  {2.0f, 30.4f, 48.3f, 6.7f, 5},
  {2.0f, 25.6f, 57.3f, 5.9f, 5},
  {0.0f, 24.5f, 52.0f, 10.6f, 5}
};
const float WT[20][5] = {
  {0.0f, 35.0f, 67.7f, 38.6f, 83.0f},
  {0.0f, 35.2f, 31.1f, 30.2f, 94.0f},
  {3.0f, 37.2f, 59.1f, 12.5f, 223.0f},
  {1.0f, 23.3f, 72.4f, 64.1f, 202.0f},
  {3.0f, 20.8f, 68.7f, 15.8f, 226.0f},
  {0.0f, 35.8f, 66.7f, 22.4f, 107.0f},
  {1.0f, 36.2f, 36.8f, 21.1f, 311.0f},
  {2.0f, 38.7f, 25.7f, 27.7f, 77.0f},
  {1.0f, 29.7f, 69.2f, 32.4f, 306.0f},
  {0.0f, 20.9f, 70.4f, 7.6f, 145.0f},
  {2.0f, 24.8f, 68.4f, 25.7f, 50.0f},
  {2.0f, 22.1f, 43.0f, 4.1f, 114.0f},
  {1.0f, 25.8f, 50.3f, 63.2f, 219.0f},
  {2.0f, 32.1f, 32.8f, 7.4f, 131.0f},
  {1.0f, 33.1f, 42.7f, 59.1f, 234.0f},
  {2.0f, 38.9f, 67.8f, 26.0f, 81.0f},
  {2.0f, 24.8f, 68.6f, 24.6f, 56.0f},
  {0.0f, 32.5f, 27.9f, 35.3f, 89.0f},
  {2.0f, 21.0f, 46.9f, 7.9f, 128.0f},
  {0.0f, 32.7f, 42.5f, 15.0f, 141.0f}
};

void setup() {
  Serial.begin(115200); delay(1500);
  Serial.println("=== TinyML benchmark ===");
  Serial.printf("CPU %d MHz, free heap %u B\n", getCpuFrequencyMhz(), ESP.getFreeHeap());
  Serial.printf("Sketch size %u B, free sketch space %u B\n", ESP.getSketchSize(), ESP.getFreeSketchSpace());

  int correct = 0;
  for (int i = 0; i < 20; i++) {
    float x[4] = {HT[i][0], HT[i][1], HT[i][2], HT[i][3]};
    uint8_t p = health_model_predict(x);
    if (p == (uint8_t)HT[i][4]) correct++;
    Serial.printf("H%02d true %d pred %u\n", i, (int)HT[i][4], p);
  }
  float err = 0;
  for (int i = 0; i < 20; i++) {
    float x[4] = {WT[i][0], WT[i][1], WT[i][2], WT[i][3]};
    float p = watering_model_predict(x);
    err += fabs(p - WT[i][4]);
    Serial.printf("W%02d true %.0f pred %.1f\n", i, WT[i][4], p);
  }
  // 1000 inferences each for a stable average time
  uint32_t t0 = micros(); volatile uint32_t s = 0;
  for (int r = 0; r < 50; r++) for (int i = 0; i < 20; i++) { float x[4] = {HT[i][0], HT[i][1], HT[i][2], HT[i][3]}; s += health_model_predict(x); }
  float avgH = (micros() - t0) / 1000.0f;
  t0 = micros(); volatile float sw = 0;
  for (int r = 0; r < 50; r++) for (int i = 0; i < 20; i++) { float x[4] = {WT[i][0], WT[i][1], WT[i][2], WT[i][3]}; sw += watering_model_predict(x); }
  float avgW = (micros() - t0) / 1000.0f;

  Serial.println("=== RESULTS ===");
  Serial.printf("Health: %d/20 correct on device, avg inference %.1f us\n", correct, avgH);
  Serial.printf("Watering: MAE %.2f mL on device, avg inference %.1f us\n", err / 20, avgW);
  Serial.printf("Free heap after inference %u B\n", ESP.getFreeHeap());
}
void loop() { delay(10000); }
