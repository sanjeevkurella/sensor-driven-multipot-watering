# Sensor-driven multi-pot watering system (ESP32 + FreeRTOS) – data, models, firmware and logs

Supplementary material for the paper *"Sensor-Driven Multi-Pot Watering System with Web-Based Monitoring
and an On-Device Advisory Plant-Health Model"* (Sensor Review, manuscript SR-11-2026-1186).

An ESP32 reads four capacitive soil-moisture sensors and drives four relay-switched pumps, one per pot.
FreeRTOS tasks separate sensing (500 ms), watering (queue, re-check, 3 s pulse ≈ 26.8 mL, 60 s cooldown,
dose limit) and a Wi-Fi dashboard. Two small Random Forest models run on the ESP32 as an **advisory layer
only**; they never switch the pumps.

## Contents

| Folder / file | What it is |
|---|---|
| `data/plant_dataset_v6.csv` (`.xlsx`) | Synthetic, rule-generated ML dataset: 12,992 rows; inputs `Plant_encoded` (0 Aloe Vera, 1 Money Plant, 2 Snake Plant, 3 Spider Plant), `Room_Temperature_C`, `Humidity_%`, `Soil_Moisture_%`; targets `Health_Score` (1–5), `Watering_Amount_ml`, `Watering_Frequency_days` (not used by the models). **Not** measured on plants or on the prototype. |
| `data_generation/` | Generator script `generate_dataset_v5_v6.py` (seed 42), which reproduces the dataset bit for bit. |
| `ml/train_compact_models.py` | Trains the deployed compact models (80/20 stratified split, seed 42). |
| `ml/models/` | Trained models: `compact_health_model.joblib` (50 trees, depth 12, 93.38 % test accuracy), `compact_watering_model.joblib` (20 trees, depth 8, MAE 9.69 mL). |
| `ml/c_headers/` | C exports for the ESP32: `health_model.h` (hard voting, used in the reported tests), `watering_model.h`, `health_model_soft.h` (soft voting; matches scikit-learn on all 2,599 test samples). |
| `ml/export_soft_vote.py` + `ml/verify/harness.c` | Regenerates `health_model_soft.h` and checks C-vs-Python agreement on the test set (needs `gcc`). |
| `ml/validate_ml.py` | Reproduces the random, grouped (1,276 environment blocks, T–RH regions, soil-moisture bands) and out-of-range (T ≥ 34 °C) validation reported in the paper. |
| `firmware/plant_rtos_ml_web/` | Final firmware: sensing + watering + Wi-Fi dashboard + on-device ML advice (Test 4). |
| `firmware/plant_rtos_test6/` | Same, plus dry-to-wet cycle markers (serial commands `c <plant> <cycle>`, `x <plant>`, `s`). |
| `firmware/plant_rtos_run72/` | 72 h comparison: pots 1–2 threshold control, pots 3–4 timer (1 pulse / 12 h); memory stats every minute; hourly summary in on-board flash (`d` print, `e` erase). |
| `firmware/hw_check/` | Hardware/reset diagnostic (prints the reset reason, tests each pump). |
| `firmware/tinyml_benchmark/` | On-ESP32 accuracy and timing benchmark of the models. |
| `tools/plant_logger.py` | PC logger: saves `pc_time,esp_ms,event,plant,value,extra` CSV plus a raw backup. |
| `analysis/timing_analysis.py` | Scan-interval, latency, heap and pump-event summary from any log. |
| `logs/` | Raw logs as saved by the logger: `test1_overnight_6p4h.csv` (Tests 1 and 2), `test3_dry_to_wet.csv`, `test4_web_ml.csv`, `run72/` (Test 5). `preliminary/` holds two early logs that are not reported in the paper: the first run, in which the dry/wet decision was reversed, and the trial used to choose the sensor position. |

## Quick start

```bash
pip install -r requirements.txt

# ML
cd ml
python train_compact_models.py        # retrain the compact models
python validate_ml.py                 # reproduce the validation table (Table IX)
python export_soft_vote.py            # export + verify the soft-voting C classifier

# logs
cd ../analysis
python timing_analysis.py ../logs/test1_overnight_6p4h.csv ../logs/test3_dry_to_wet.csv ../logs/test4_web_ml.csv
```

### Firmware (Arduino IDE, ESP32 core)
1. Open the `.ino` in its folder; keep `health_model.h` and `watering_model.h` next to it.
2. *Tools → Partition Scheme → Huge APP (3MB No OTA)*.
3. Put your Wi-Fi name and password in `WIFI_SSID` / `WIFI_PASS` (placeholders in this repository).
4. Upload, close the Serial Monitor, then log with
   `python tools/plant_logger.py COM5 --name run72 --reset` (use your port; `--reset` only at the start of a run).

Pins: sensors GPIO 32, 33, 34, 35 (ADC1); relays GPIO 25, 26, 27, 14 (active LOW).

## Log format

Every line: `pc_time,esp_ms,event,plant,value,extra` (plant 1–4, 0 = system).

| event | value | extra |
|---|---|---|
| `SOIL` | averaged ADC reading (higher = drier) | `DRY` / `WET` (threshold 2000) |
| `QUEUED` | reading that triggered the request | – |
| `PUMP_ON` | re-check reading | queue wait (ms) |
| `PUMP_OFF` | reading at pump stop | pulse length (ms) |
| `SKIP` / `LIMIT` | reading | re-check found wet / daily dose limit reached |
| `STATS` | longest scan period in the last minute (ms) | `freeHeap;sensorStack;waterStack;webStack[;largestFreeBlock;minFreeHeap]` |
| `ML` | health class 1–5 | `volume_mL;soil%;species;temp;RH;time_us;reason` |
| `WIFI` | connect time (ms) | IP |
| `BOOT` | 0 | firmware id and settings |
| `CYCLE_START` / `WET_CONFIRMED` / `CYCLE_DONE` / `CYCLE_ABORT` | see `plant_rtos_test6.ino` header | |
| `TIMER_DUE` / `HOUR` / `DAY` / `END` | see `plant_rtos_run72.ino` header | |

## Notes and limitations
* The ML dataset is synthetic; its labels follow a deterministic rule, so model accuracy measures how well
  the forest reproduces that rule, not real plant health. The models are advisory only.
* The predicted watering volumes are per-session amounts for an unspecified pot size and are **not** doses
  for the 500 mL pots of the prototype.

## Citation
If you use this material, please cite the dataset/software record (DOI: `10.5281/zenodo.25368390`; see [CITATION.cff](CITATION.cff)) and the accompanying paper (citation to be added on publication).

## Licence
Dual-licensed (see [LICENSE](LICENSE)):
- **MIT Licence** for all source code (`data_generation/`, `ml/*.py`, `ml/c_headers/`, `ml/verify/`, `firmware/`, `tools/`, `analysis/`).
- **CC BY 4.0** for datasets and experimental logs (`data/`, `logs/`, `ml/models/`).
