"""
Export the compact health classifier to C with SOFT voting (leaf class probabilities),
so that the C code reproduces scikit-learn's predict() exactly, and verify it.

  python export_soft_vote.py            -> c_headers/health_model_soft.h  + parity report
Requires gcc for the parity check (verify/harness.c).

Details
 * Leaves store the 5 class probabilities as uint16 (p * 65535); the C code sums them over trees.
 * Thresholds are exported as the largest float32 not above sklearn's float64 threshold, because
   sklearn compares float32 inputs with float64 thresholds. Plain rounding gave 2/2,599 mismatches.
"""
import os, subprocess, joblib, numpy as np, pandas as pd
from sklearn.model_selection import train_test_split

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL = os.path.join(HERE, "models", "compact_health_model.joblib")
DATA = os.path.join(HERE, "..", "data", "plant_dataset_v6.xlsx")
OUT = os.path.join(HERE, "c_headers", "health_model_soft.h")
F = ["Plant_encoded", "Room_Temperature_C", "Humidity_%", "Soil_Moisture_%"]

m = joblib.load(MODEL)
df = pd.read_excel(DATA)
X, y = df[F], df.Health_Score.astype(int)
_, Xte, _, yte = train_test_split(X, y, test_size=.2, random_state=42, stratify=y)

feat, thr, L, Rr, P, roots, off = [], [], [], [], [], [], 0
for est in m.estimators_:
    t = est.tree_; roots.append(off)
    v = t.value[:, 0, :]; v = v / v.sum(1, keepdims=True)
    for i in range(t.node_count):
        leaf = t.children_left[i] == -1
        feat.append(-2 if leaf else int(t.feature[i]))
        th64 = t.threshold[i]; th32 = np.float32(th64)
        if not leaf and float(th32) > th64:
            th32 = np.nextafter(th32, np.float32(-np.inf))
        thr.append(float(th32) if not leaf else 0.0)
        L.append(-1 if leaf else int(t.children_left[i]) + off)
        Rr.append(-1 if leaf else int(t.children_right[i]) + off)
        P.append([int(round(p * 65535)) for p in v[i]] if leaf else None)
    off += t.node_count
leaves = [i for i in range(off) if feat[i] == -2]
for k, i in enumerate(leaves):
    L[i] = k                                   # for a leaf, left[] holds its row in leafprob[]

def arr(ctype, name, vals, per=12):
    s = f"static const {ctype} {name}[{len(vals)}] PROGMEM = {{\n"
    for j in range(0, len(vals), per):
        s += "  " + ", ".join(vals[j:j + per]) + ",\n"
    return s + "};\n"

nc = len(m.classes_)
hdr = ["#ifndef HEALTH_MODEL_SOFT_H\n#define HEALTH_MODEL_SOFT_H\n#ifdef ARDUINO\n#include <Arduino.h>\n#include <pgmspace.h>\n#else\n#include <stdint.h>\n#define PROGMEM\n#define pgm_read_byte(a) (*(a))\n#define pgm_read_dword(a) (*(a))\n#define pgm_read_float(a) (*(a))\n#define pgm_read_word(a) (*(a))\n#endif\n",
       f"// Soft-voting Random Forest: {m.n_estimators} trees, {off} nodes, {len(leaves)} leaves, {nc} classes\n",
       f"#define HM_N_TREES {m.n_estimators}\n#define HM_N_CLASSES {nc}\n",
       arr("int8_t", "hm_feature", [str(x) for x in feat], 24),
       arr("float", "hm_threshold", [repr(np.float32(x).item()) + "f" for x in thr], 8),
       arr("int32_t", "hm_left", [str(x) for x in L]), arr("int32_t", "hm_right", [str(x) for x in Rr]),
       arr("uint16_t", "hm_leafprob", [str(p) for i in leaves for p in P[i]], 15),
       arr("int32_t", "hm_roots", [str(x) for x in roots], 10),
       """// Returns health score 1..5. probs_out (optional, 5 floats) receives the averaged class probabilities.
static inline uint8_t health_model_predict_soft(const float x[4], float *probs_out) {
  uint32_t acc[HM_N_CLASSES] = {0};
  for (int t = 0; t < HM_N_TREES; ++t) {
    int32_t node = (int32_t)pgm_read_dword(&hm_roots[t]);
    for (;;) {
      int8_t f = (int8_t)pgm_read_byte(&hm_feature[node]);
      if (f == -2) {
        int32_t leaf = (int32_t)pgm_read_dword(&hm_left[node]);
        for (int c = 0; c < HM_N_CLASSES; ++c) acc[c] += pgm_read_word(&hm_leafprob[leaf * HM_N_CLASSES + c]);
        break;
      }
      float th = pgm_read_float(&hm_threshold[node]);
      node = (x[f] <= th) ? (int32_t)pgm_read_dword(&hm_left[node]) : (int32_t)pgm_read_dword(&hm_right[node]);
    }
  }
  uint8_t best = 0;
  for (uint8_t c = 1; c < HM_N_CLASSES; ++c) if (acc[c] > acc[best]) best = c;
  if (probs_out) for (int c = 0; c < HM_N_CLASSES; ++c) probs_out[c] = acc[c] / (65535.0f * HM_N_TREES);
  return best + 1;
}
#endif
"""]
open(OUT, "w").write("".join(hdr))
print(f"wrote {OUT}: {off} nodes, {len(leaves)} leaves")

# ---- parity check on the full test set ----
vdir = os.path.join(HERE, "verify")
Xte.astype(np.float32).to_csv(os.path.join(vdir, "xte.csv"), index=False, header=False)
sk = m.predict(Xte)
exe = os.path.join(vdir, "harness")
subprocess.run(["gcc", "-O2", "-I", os.path.join(HERE, "c_headers"), "-o", exe, os.path.join(vdir, "harness.c")], check=True)
c = np.array(subprocess.run([exe, os.path.join(vdir, "xte.csv")], capture_output=True, text=True, check=True).stdout.split(), dtype=int)
print(f"test samples {len(c)} | C accuracy {(c == yte.values).mean():.4f} | sklearn accuracy {(sk == yte.values).mean():.4f} | "
      f"C vs sklearn agreement {(c == sk).mean():.4f} ({(c != sk).sum()} mismatches)")
