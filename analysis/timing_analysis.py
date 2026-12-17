"""
Timing / latency distributions from logger CSVs (paper Table VI) and a quick summary of any log.

  python timing_analysis.py ../logs/test1_overnight_6p4h.csv ../logs/test3_dry_to_wet.csv ../logs/test4_web_ml.csv

For each log: duration, scan-interval distribution per plant (consecutive SOIL lines), longest scan period
per minute (STATS), heap range, pump events (queue wait, first-dry-to-pump time, pulse length) and ML timing.
Note: run72 firmware logs SOIL only every 60 s except around pump events, so its scan-interval
distribution must be taken from STATS (longest scan period per minute), not from SOIL spacing.
"""
import sys, numpy as np, pandas as pd

def q(a):
    a = np.asarray(a, float)
    return f"n={len(a)} min={a.min():.0f} median={np.median(a):.0f} p99={np.percentile(a, 99):.0f} max={a.max():.0f}" if len(a) else "n=0"

for path in sys.argv[1:]:
    d = pd.read_csv(path, dtype=str, keep_default_na=False)
    d["ms"] = d.esp_ms.astype(int); d["pl"] = d.plant.replace("", "0").astype(int)
    print(f"\n=== {path}\nduration {(d.ms.max() - d.ms.min()) / 3.6e6:.2f} h, {len(d)} lines")
    s = d[d.event == "SOIL"]
    iv = np.concatenate([np.diff(s[s.pl == p].ms.values) for p in range(1, 5)])
    print("scan interval (ms):", q(iv))
    st = d[d.event == "STATS"]
    if len(st):
        print("longest scan period per minute (ms):", q(st.value.astype(int)))
        heap = st.extra.str.split(";").str[0].astype(int)
        print(f"free heap: {heap.min()} - {heap.max()} B")
        f = st.extra.str.split(";")
        if f.str.len().max() >= 6:
            print("largest free block (B):", q(f.str[4].astype(int)), "| min free heap ever:", f.str[5].astype(int).min())
    for _, r in d[d.event == "PUMP_ON"].iterrows():
        prior = d[(d.pl == r.pl) & (d.ms <= r.ms)]
        ss = prior[prior.event == "SOIL"]; wet = ss[ss.extra == "WET"].ms
        fd = ss[(ss.extra == "DRY") & (ss.ms > (wet.max() if len(wet) else -1))].ms.min()
        off = d[(d.event == "PUMP_OFF") & (d.pl == r.pl) & (d.ms > r.ms)]
        print(f"pump plant {r.pl} at {r.ms/1000:.1f} s: recheck {r.value}, queue wait {r.extra} ms, "
              f"first-dry->pump {'-' if np.isnan(fd) else int(r.ms - fd)} ms, pulse {off.extra.iloc[0] if len(off) else '?'} ms")
    ml = d[d.event == "ML"]
    if len(ml):
        print("ML both models per plant (us):", q(ml.extra.str.split(";").str[5].astype(int)))
    for ev in ["TIMER_DUE", "DAY", "HOUR", "SKIP", "LIMIT", "WET_CONFIRMED", "CYCLE_DONE", "END"]:
        n = (d.event == ev).sum()
        if n: print(f"{ev}: {n}")
