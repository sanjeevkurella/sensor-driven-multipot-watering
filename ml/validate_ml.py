"""
Reproduce the classifier/regressor validation reported in the paper (Table IX and Section V-E).

  python validate_ml.py

Protocols (all random_state = 42):
  * random stratified 5-fold CV
  * GroupKFold(5), unshuffled, over 1,276 environment blocks:
      species x floor(T/4) x floor(RH/10) x floor(SM/5)
  * GroupKFold(5) over a 6 x 6 temperature-humidity grid and over 5 soil-moisture bands
  * out-of-range holdout: train on T < 34 degC, test on T >= 34 degC
Compact classifier here = RandomForestClassifier(50, max_depth=12, random_state=42)
(the deployed model additionally uses min_samples_leaf=2, max_features='sqrt'; see train_compact_models.py).
Results with scikit-learn 1.9: compact 93.64 / 84.26 / 79.43 / 58.98 / 31.93 %;
regressor MAE 9.93 mL (R2 0.9732) random, 9.93 mL (R2 0.9725) environment blocks.
"""
import os, numpy as np, pandas as pd
from sklearn.ensemble import RandomForestClassifier, RandomForestRegressor
from sklearn.model_selection import StratifiedKFold, GroupKFold, KFold, cross_validate

HERE = os.path.dirname(os.path.abspath(__file__))
df = pd.read_excel(os.path.join(HERE, "..", "data", "plant_dataset_v6.xlsx"))
F = ["Plant_encoded", "Room_Temperature_C", "Humidity_%", "Soil_Moisture_%"]
X, y, yw = df[F], df.Health_Score, df.Watering_Amount_ml

env = (df.Plant_encoded.astype(int).astype(str) + "_" + (df.Room_Temperature_C // 4).astype(int).astype(str) + "_" +
       (df["Humidity_%"] // 10).astype(int).astype(str) + "_" + (df["Soil_Moisture_%"] // 5).astype(int).astype(str))
trh = (pd.cut(df.Room_Temperature_C, 6, labels=False).astype(str) + "_" + pd.cut(df["Humidity_%"], 6, labels=False).astype(str))
smb = pd.cut(df["Soil_Moisture_%"], 5, labels=False)
print(f"environment blocks: {env.nunique()}")

models = {"compact (50 trees, depth 12)": lambda: RandomForestClassifier(50, max_depth=12, random_state=42, n_jobs=-1),
          "300-tree RF": lambda: RandomForestClassifier(300, random_state=42, n_jobs=-1)}
for name, mk in models.items():
    print(f"\n== {name}")
    r = cross_validate(mk(), X, y, cv=StratifiedKFold(5, shuffle=True, random_state=42))["test_score"]
    print(f"random stratified 5-fold      {100*r.mean():6.2f} +/- {100*r.std():.2f} %")
    for label, g in [("environment blocks (1,276)", env), ("6x6 temperature-humidity", trh), ("5 soil-moisture bands", smb)]:
        res = cross_validate(mk(), X, y, cv=GroupKFold(5), groups=g, scoring=["accuracy", "f1_macro"])
        print(f"grouped: {label:26s} {100*res['test_accuracy'].mean():6.2f} +/- {100*res['test_accuracy'].std():.2f} %"
              f"   macro-F1 {100*res['test_f1_macro'].mean():.2f} %")
    tr = df.Room_Temperature_C < 34
    acc = (mk().fit(X[tr], y[tr]).predict(X[~tr]) == y[~tr]).mean()
    print(f"train T<34, test T>=34 (n={int((~tr).sum())})  {100*acc:6.2f} %")

reg = lambda: RandomForestRegressor(20, max_depth=8, random_state=42, n_jobs=-1)
sp = list(StratifiedKFold(5, shuffle=True, random_state=42).split(X, df.Plant_encoded))   # random folds stratified by species
for label, cv, g in [("random 5-fold (stratified by species)", sp, None), ("environment blocks", GroupKFold(5), env)]:
    res = cross_validate(reg(), X, yw, cv=cv, groups=g, scoring=["neg_mean_absolute_error", "r2"])
    print(f"\nregressor (20 trees, depth 8), {label}: MAE {-res['test_neg_mean_absolute_error'].mean():.2f} mL, R2 {res['test_r2'].mean():.4f}")
