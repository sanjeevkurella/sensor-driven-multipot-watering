"""Original synthetic dataset generation logic (v5 Health_Score + v6 Watering targets).

Reproduces ../data/plant_dataset_v6.csv bit for bit using np.random.default_rng(42).

Notes documented for full transparency:
  1. Outer bounds (min, max) for Soil_Moisture_%, Room_Temperature_C, and Humidity_% were
     carried over from earlier project iterations (v3/v4); optimal bands (opt_lo, opt_hi)
     were heuristic horticultural comfort ranges selected around ~27 C indoor conditions.
  2. In v5, compute_health() evaluates on unrounded floats during rejection sampling, then
     rounds features to 0.1 and calls drop_duplicates() (13,000 -> 12,992 rows; 8 blank
     rows in v5 Excel caused by index-based row writing were removed in v6).
  3. In v6, hs_factor is computed in generate_watering() but unused (dead code), so
     Watering_Amount_ml depends directly on Plant_encoded, Soil_Moisture_%, and
     Room_Temperature_C plus 8% Gaussian noise.
  4. Watering_Frequency_days (an auxiliary column NOT used by either deployed ESP32 model)
     contains an inverted humidity term ((H_REF - h) shortens intervals at high humidity).
     ../data/plant_dataset_v6.csv is preserved unmodified so all manuscript tables and
     ESP32 runs remain exact and reproducible.
"""

from __future__ import annotations

import hashlib
import os
import numpy as np
import pandas as pd


def score_band(x: float, opt_lo: float, opt_hi: float, lo: float, hi: float) -> float:
    if x < opt_lo:
        return max(0.0, (x - lo) / (opt_lo - lo))
    if x > opt_hi:
        return max(0.0, (hi - x) / (hi - opt_hi))
    return 1.0


PLANT_PARAMS = {
    0: {"name": "Aloe Vera",    "sm": (10, 20, 4, 42),  "temp": (22, 35, 18, 40),     "hum": (35, 60, 26, 76), "w": (0.50, 0.25, 0.25)},
    1: {"name": "Money Plant",  "sm": (50, 65, 15, 70), "temp": (20, 32, 18.6, 38.3), "hum": (55, 80, 36, 84), "w": (0.45, 0.25, 0.30)},
    2: {"name": "Snake Plant",  "sm": (5, 12, 3, 28),   "temp": (20, 35, 18, 40),     "hum": (30, 60, 24, 70), "w": (0.50, 0.25, 0.25)},
    3: {"name": "Spider Plant", "sm": (40, 55, 10, 62), "temp": (18, 30, 18, 39.7),   "hum": (50, 75, 34, 82), "w": (0.45, 0.25, 0.30)},
}

PLANT_CFG = {
    0: {"name": "Aloe Vera",    "wa_lo": 60,  "wa_hi": 180, "wf_lo": 7,  "wf_hi": 21},
    1: {"name": "Money Plant",  "wa_lo": 120, "wa_hi": 350, "wf_lo": 2,  "wf_hi": 8},
    2: {"name": "Snake Plant",  "wa_lo": 50,  "wa_hi": 170, "wf_lo": 10, "wf_hi": 30},
    3: {"name": "Spider Plant", "wa_lo": 100, "wa_hi": 250, "wf_lo": 4,  "wf_hi": 10},
}

T_REF, H_REF = 26.0, 55.0
SM_REF = {0: 15.0, 1: 57.5, 2: 8.5, 3: 47.5}


def compute_health(pe: int, t: float, h: float, sm: float) -> int:
    p = PLANT_PARAMS[pe]
    ws, wt, wh = p["w"]
    s_sm = score_band(sm, *p["sm"])
    s_temp = score_band(t, *p["temp"])
    s_hum = score_band(h, *p["hum"])
    w = (ws * s_sm + wt * s_temp + wh * s_hum) * (0.65 + 0.35 * min(s_sm, s_temp, s_hum))
    return max(1, min(5, int(round(1 + w * 4))))


def generate_v5(seed: int = 42, n_per_cell: int = 650) -> pd.DataFrame:
    rng = np.random.default_rng(seed)
    records = []
    for pe, p in PLANT_PARAMS.items():
        sm_lo, sm_hi = p["sm"][2], p["sm"][3]
        t_lo, t_hi = p["temp"][2], p["temp"][3]
        h_lo, h_hi = p["hum"][2], p["hum"][3]
        opt_sm_lo, opt_sm_hi = p["sm"][0], p["sm"][1]
        opt_t_lo, opt_t_hi = p["temp"][0], p["temp"][1]
        opt_h_lo, opt_h_hi = p["hum"][0], p["hum"][1]

        for target_hs in range(1, 6):
            collected, attempts = [], 0
            while len(collected) < n_per_cell and attempts < 3_000_000:
                attempts += 1
                if target_hs <= 2:
                    s = int(rng.integers(0, 3))
                    if s == 0:
                        sm = (
                            rng.uniform(sm_hi * 0.55, sm_hi)
                            if pe in (0, 2)
                            else rng.uniform(sm_lo, sm_lo + (sm_hi - sm_lo) * 0.28)
                        )
                        t = rng.uniform(t_lo, t_hi)
                        h = rng.uniform(h_lo, h_hi)
                    elif s == 1:
                        sm = rng.uniform(sm_lo, sm_hi)
                        t = (
                            rng.uniform(t_hi * 0.88, t_hi)
                            if rng.random() < 0.6
                            else rng.uniform(t_lo, t_lo + (t_hi - t_lo) * 0.2)
                        )
                        h = rng.uniform(h_lo, h_hi)
                    else:
                        sm = rng.uniform(sm_lo, sm_hi)
                        t = rng.uniform(t_lo, t_hi)
                        h = (
                            rng.uniform(h_hi * 0.88, h_hi)
                            if rng.random() < 0.5
                            else rng.uniform(h_lo, h_lo + (h_hi - h_lo) * 0.2)
                        )
                elif target_hs == 5:
                    sm = rng.uniform(opt_sm_lo, opt_sm_hi)
                    t = rng.uniform(opt_t_lo, opt_t_hi)
                    h = rng.uniform(opt_h_lo, opt_h_hi)
                else:
                    sm = rng.uniform(sm_lo, sm_hi)
                    t = rng.uniform(t_lo, t_hi)
                    h = rng.uniform(h_lo, h_hi)

                if compute_health(pe, float(t), float(h), float(sm)) == target_hs:
                    collected.append(
                        {
                            "Plant_encoded": pe,
                            "Room_Temperature_C": round(float(t), 1),
                            "Humidity_%": round(float(h), 1),
                            "Soil_Moisture_%": round(float(sm), 1),
                            "Health_Score": target_hs,
                        }
                    )
            records.extend(collected)

    return pd.DataFrame(records).drop_duplicates().reset_index(drop=True)


def add_v6_watering(df_v5: pd.DataFrame, seed: int = 42) -> pd.DataFrame:
    rng = np.random.default_rng(seed)
    df_out = df_v5.copy()
    wa_list, wf_list = [], []
    for _, row in df_out.iterrows():
        pe = int(row["Plant_encoded"])
        sm = float(row["Soil_Moisture_%"])
        t = float(row["Room_Temperature_C"])
        h = float(row["Humidity_%"])
        hs = int(row["Health_Score"])

        cfg = PLANT_CFG[pe]
        wa_lo, wa_hi = cfg["wa_lo"], cfg["wa_hi"]
        wf_lo, wf_hi = cfg["wf_lo"], cfg["wf_hi"]
        wa_mid, wf_mid = (wa_lo + wa_hi) / 2.0, (wf_lo + wf_hi) / 2.0

        dryness = float(np.clip((SM_REF[pe] - sm) / (SM_REF[pe] - 0.1 + 0.01), -1.0, 1.0))
        temp_boost = (t - T_REF) / (40.0 - T_REF) * 0.15
        _hs_factor = (hs - 3) / 4.0  # preserved dead variable from original script

        wa_raw = wa_mid + dryness * (wa_hi - wa_lo) * 0.38 + temp_boost * (wa_hi - wa_lo) * 0.5
        wa_raw = float(np.clip(wa_raw, wa_lo, wa_hi))
        wa = int(np.clip(round(wa_raw + rng.normal(0, (wa_hi - wa_lo) * 0.08)), wa_lo, wa_hi))

        hum_effect = (H_REF - h) / (H_REF - 24.0 + 0.01) * 0.20
        hs_wf_factor = -dryness * (1.0 - hs / 5.0) * 0.15
        wf_raw = wf_mid - dryness * (wf_hi - wf_lo) * 0.35 + hum_effect * (wf_hi - wf_lo) * 0.5 + hs_wf_factor * (wf_hi - wf_lo)
        wf_raw = float(np.clip(wf_raw, wf_lo, wf_hi))
        wf = int(np.clip(round(wf_raw + rng.normal(0, (wf_hi - wf_lo) * 0.08)), wf_lo, wf_hi))

        wa_list.append(wa)
        wf_list.append(wf)

    df_out["Watering_Amount_ml"] = wa_list
    df_out["Watering_Frequency_days"] = wf_list
    return df_out


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    csv_path = os.path.join(here, "..", "data", "plant_dataset_v6.csv")

    df_gen = add_v6_watering(generate_v5(seed=42), seed=42)
    df_disk = pd.read_csv(csv_path)

    gen_bytes = df_gen.to_csv(index=False, lineterminator="\n").encode("utf-8")
    with open(csv_path, "rb") as f:
        disk_bytes = f.read()

    print("Generated shape:", df_gen.shape, "| Disk shape:", df_disk.shape)
    print("DataFrame exact match:", df_gen.equals(df_disk))
    print("Byte-for-byte LF CSV match:", gen_bytes == disk_bytes, f"({len(gen_bytes)} bytes)")
    print("SHA-256:", hashlib.sha256(gen_bytes).hexdigest())
