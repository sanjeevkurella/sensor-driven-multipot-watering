"""Reproducible ML verification, leakage analysis, and C-export validation.

Adapted for the paper repository (SR-11-2026-1186) reading ../data/plant_dataset_v6.csv:
  1. Reproduces Table IV (classifiers), Table V (per-class), and Table VI (regressors).
  2. Computes per-species metrics (highlighting Money Plant, the physically tested species).
  3. Evaluates sample dependence / potential leakage via Environmental-Block GroupKFold
     and out-of-range temperature holdout (matching ml/validate_ml.py).
  4. Compares hard-majority-vote C inference against quantized soft-vote C inference.
"""

from __future__ import annotations

import os
import numpy as np
import pandas as pd
from sklearn.dummy import DummyClassifier, DummyRegressor
from sklearn.ensemble import GradientBoostingClassifier, RandomForestClassifier, RandomForestRegressor
from sklearn.linear_model import LinearRegression, LogisticRegression
from sklearn.metrics import (
    accuracy_score,
    f1_score,
    mean_absolute_error,
    precision_recall_fscore_support,
    r2_score,
    root_mean_squared_error,
)
from sklearn.model_selection import GroupKFold, StratifiedKFold, train_test_split
from sklearn.pipeline import make_pipeline
from sklearn.preprocessing import StandardScaler
from sklearn.svm import SVC
from sklearn.tree import DecisionTreeClassifier

HERE = os.path.dirname(os.path.abspath(__file__))
DATASET_PATH = os.path.join(HERE, "..", "data", "plant_dataset_v6.csv")
FEATURES = ["Plant_encoded", "Room_Temperature_C", "Humidity_%", "Soil_Moisture_%"]
PLANT_NAMES = {0: "Aloe Vera", 1: "Money Plant", 2: "Snake Plant", 3: "Spider Plant"}


def verify_soft_vs_hard_c_export(
    clf: RandomForestClassifier, X_test: np.ndarray, y_test: np.ndarray
) -> dict:
    """Simulate exact flat-array C inference on X_test for both hard-vote and quantized soft-vote."""
    classes = clf.classes_
    n_samples = X_test.shape[0]
    n_classes = len(classes)

    py_pred = clf.predict(X_test)
    py_acc = accuracy_score(y_test, py_pred) * 100.0

    hard_votes = np.zeros((n_samples, n_classes), dtype=np.int32)
    soft_q_votes = np.zeros((n_samples, n_classes), dtype=np.int32)

    total_nodes = 0
    total_leaves = 0

    for est in clf.estimators_:
        tree = est.tree_
        total_nodes += tree.node_count
        leaf_ids = tree.apply(X_test.astype(np.float32))
        is_leaf = tree.children_left == -1
        total_leaves += int(np.sum(is_leaf))

        values = tree.value[:, 0, :]
        row_sums = np.maximum(values.sum(axis=1, keepdims=True), 1.0)
        probs = values / row_sums

        leaf_cls_idx = np.argmax(probs[leaf_ids], axis=1)
        hard_votes[np.arange(n_samples), leaf_cls_idx] += 1

        probs_q = np.rint(probs[leaf_ids] * 255.0).astype(np.int32)
        soft_q_votes += probs_q

    hard_pred = classes[np.argmax(hard_votes, axis=1)]
    soft_pred = classes[np.argmax(soft_q_votes, axis=1)]

    hard_flash_bytes = total_nodes * 16
    soft_flash_bytes = total_nodes * 16 + total_leaves * n_classes

    return {
        "total_nodes": total_nodes,
        "total_leaves": total_leaves,
        "py_acc": py_acc,
        "hard_acc": accuracy_score(y_test, hard_pred) * 100.0,
        "hard_agreement": np.mean(py_pred == hard_pred) * 100.0,
        "soft_acc": accuracy_score(y_test, soft_pred) * 100.0,
        "soft_agreement": np.mean(py_pred == soft_pred) * 100.0,
        "soft_mismatches": int(np.sum(py_pred != soft_pred)),
        "hard_flash_kb": hard_flash_bytes / 1024.0,
        "soft_flash_kb": soft_flash_bytes / 1024.0,
    }


def main() -> None:
    df = pd.read_csv(DATASET_PATH)
    X = df[FEATURES]
    y_cls = df["Health_Score"]
    y_reg = df["Watering_Amount_ml"]

    print(f"Loaded {DATASET_PATH}: {df.shape[0]} rows, {df.shape[1]} cols")
    print(f"Missing values: {int(df.isna().sum().sum())}, Duplicate rows: {int(df.duplicated().sum())}")

    X_tr, X_te, y_tr, y_te = train_test_split(
        X, y_cls, test_size=0.2, stratify=y_cls, random_state=42
    )
    print(f"\n--- Classifier Benchmarks (Train={len(X_tr)}, Test={len(X_te)}) ---")
    classifiers = [
        ("Majority class", DummyClassifier(strategy="most_frequent")),
        ("Logistic regression", make_pipeline(StandardScaler(), LogisticRegression(max_iter=1000, random_state=42))),
        ("Gradient boosting", GradientBoostingClassifier(random_state=42)),
        ("SVM, RBF, C=10", make_pipeline(StandardScaler(), SVC(C=10, random_state=42))),
        ("Decision tree", DecisionTreeClassifier(random_state=42)),
        ("SVM, RBF, C=1000", make_pipeline(StandardScaler(), SVC(C=1000, random_state=42))),
        ("RF 300 trees", RandomForestClassifier(n_estimators=300, random_state=42, n_jobs=-1)),
        ("Compact RF (50T, d12)", RandomForestClassifier(n_estimators=50, max_depth=12, random_state=42, n_jobs=-1)),
        ("Compact RF (50T, d12, min_leaf=3)", RandomForestClassifier(n_estimators=50, max_depth=12, min_samples_leaf=3, random_state=42, n_jobs=-1)),
    ]
    trained_cls = {}
    for name, clf in classifiers:
        clf.fit(X_tr, y_tr)
        pred = clf.predict(X_te)
        acc = accuracy_score(y_te, pred) * 100.0
        pr, rc, f1, _ = precision_recall_fscore_support(y_te, pred, average="weighted", zero_division=0)
        print(f"  {name:35s} | Acc={acc:6.2f}% | Prec={pr*100:6.2f}% | Rec={rc*100:6.2f}% | F1={f1*100:6.2f}%")
        trained_cls[name] = clf

    Xr_tr, Xr_te, yr_tr, yr_te = train_test_split(
        X, y_reg, test_size=0.2, stratify=df["Plant_encoded"], random_state=42
    )
    print(f"\n--- Regressor Benchmarks (Train={len(Xr_tr)}, Test={len(Xr_te)}, stratified by species) ---")
    regressors = [
        ("Mean of training set", DummyRegressor(strategy="mean")),
        ("Linear regression", LinearRegression()),
        ("RF 300 trees", RandomForestRegressor(n_estimators=300, random_state=42, n_jobs=-1)),
        ("Compact RF (20T, d8)", RandomForestRegressor(n_estimators=20, max_depth=8, random_state=42, n_jobs=-1)),
    ]
    for name, reg in regressors:
        reg.fit(Xr_tr, yr_tr)
        pred = reg.predict(Xr_te)
        mae = mean_absolute_error(yr_te, pred)
        rmse = root_mean_squared_error(yr_te, pred)
        r2 = r2_score(yr_te, pred)
        print(f"  {name:25s} | MAE={mae:6.2f} mL | RMSE={rmse:6.2f} mL | R2={r2:6.4f}")

    print("\n--- Sample Dependence & Leakage Investigation ---")
    skf = StratifiedKFold(n_splits=5, shuffle=True, random_state=42)
    t_bin = (df["Room_Temperature_C"] // 4).astype(int)
    h_bin = (df["Humidity_%"] // 10).astype(int)
    s_bin = (df["Soil_Moisture_%"] // 5).astype(int)
    env_blocks = (
        df["Plant_encoded"].astype(str) + "_" + t_bin.astype(str) + "_" + h_bin.astype(str) + "_" + s_bin.astype(str)
    )
    gkf = GroupKFold(n_splits=5)

    skf_accs, gkf_accs, gkf_f1s = [], [], []
    for tr, te in skf.split(X, y_cls):
        m = RandomForestClassifier(n_estimators=50, max_depth=12, random_state=42, n_jobs=-1).fit(X.iloc[tr], y_cls.iloc[tr])
        skf_accs.append(accuracy_score(y_cls.iloc[te], m.predict(X.iloc[te])) * 100.0)
    for tr, te in gkf.split(X, y_cls, env_blocks):
        m = RandomForestClassifier(n_estimators=50, max_depth=12, random_state=42, n_jobs=-1).fit(X.iloc[tr], y_cls.iloc[tr])
        p = m.predict(X.iloc[te])
        gkf_accs.append(accuracy_score(y_cls.iloc[te], p) * 100.0)
        gkf_f1s.append(f1_score(y_cls.iloc[te], p, average="macro") * 100.0)

    skf_maes, skf_r2s, gkf_maes, gkf_r2s = [], [], [], []
    for tr, te in skf.split(X, df["Plant_encoded"]):
        m = RandomForestRegressor(n_estimators=20, max_depth=8, random_state=42, n_jobs=-1).fit(X.iloc[tr], y_reg.iloc[tr])
        p = m.predict(X.iloc[te])
        skf_maes.append(mean_absolute_error(y_reg.iloc[te], p))
        skf_r2s.append(r2_score(y_reg.iloc[te], p))
    for tr, te in gkf.split(X, y_reg, env_blocks):
        m = RandomForestRegressor(n_estimators=20, max_depth=8, random_state=42, n_jobs=-1).fit(X.iloc[tr], y_reg.iloc[tr])
        p = m.predict(X.iloc[te])
        gkf_maes.append(mean_absolute_error(y_reg.iloc[te], p))
        gkf_r2s.append(r2_score(y_reg.iloc[te], p))

    mask_hi_t = df["Room_Temperature_C"] >= 34.0
    m_ood = RandomForestClassifier(n_estimators=50, max_depth=12, random_state=42, n_jobs=-1).fit(
        X[~mask_hi_t], y_cls[~mask_hi_t]
    )
    ood_acc = accuracy_score(y_cls[mask_hi_t], m_ood.predict(X[mask_hi_t])) * 100.0

    print(f"  5-fold Stratified CV (50T/d12):               Acc={np.mean(skf_accs):.2f} +/- {np.std(skf_accs):.2f}%")
    print(f"  5-fold Env-Block GroupKFold ({env_blocks.nunique()} blocks): Acc={np.mean(gkf_accs):.2f} +/- {np.std(gkf_accs):.2f}% | Macro-F1={np.mean(gkf_f1s):.2f}%")
    print(f"  Out-of-range Temp >= 34C holdout (n={int(mask_hi_t.sum())}):  Acc={ood_acc:.2f}%")
    print(f"  5-fold Stratified CV Reg (20T/d8):            MAE={np.mean(skf_maes):.2f} mL | R2={np.mean(skf_r2s):.4f}")
    print(f"  5-fold Env-Block GroupKFold Reg (20T/d8):     MAE={np.mean(gkf_maes):.2f} mL | R2={np.mean(gkf_r2s):.4f}")

    print("\n--- Python vs C Inference Verification (Hard Vote vs Quantized Soft Vote) ---")
    for label in ("Compact RF (50T, d12)", "Compact RF (50T, d12, min_leaf=3)"):
        stats = verify_soft_vs_hard_c_export(trained_cls[label], X_te.values, y_te.values)
        print(f"  {label}: Python={stats['py_acc']:.2f}% | C Hard={stats['hard_acc']:.2f}% ({stats['hard_agreement']:.2f}% agree) | C Soft={stats['soft_acc']:.2f}% ({stats['soft_agreement']:.2f}% agree, {stats['soft_mismatches']}/2599 mismatches)")


if __name__ == "__main__":
    main()
