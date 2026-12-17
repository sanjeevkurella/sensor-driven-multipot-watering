"""
Reproducibly train the compact TinyML models.

Input:
  plant_dataset_v6.xlsx

Output:
  compact_health_model.joblib
  compact_watering_model.joblib

The ESP32 deployment uses the generated C++ headers, not these joblib files.
"""
import joblib, pandas as pd
from sklearn.model_selection import train_test_split
from sklearn.ensemble import RandomForestClassifier, RandomForestRegressor

DATA="../data/plant_dataset_v6.xlsx"
FEATURES=["Plant_encoded","Room_Temperature_C","Humidity_%","Soil_Moisture_%"]

df=pd.read_excel(DATA)
X=df[FEATURES]
y_health=df["Health_Score"].astype(int)
y_water=df["Watering_Amount_ml"].astype(float)

Xtr,Xte,ytr,yte=train_test_split(X,y_health,test_size=.20,random_state=42,stratify=y_health)
Xtrr,Xter,ytrr,yter=train_test_split(X,y_water,test_size=.20,random_state=42,stratify=df["Plant_encoded"])

health=RandomForestClassifier(
    n_estimators=50,max_depth=12,min_samples_leaf=2,max_features="sqrt",
    random_state=42,n_jobs=-1
)
health.fit(Xtr,ytr)

water=RandomForestRegressor(
    n_estimators=20,max_depth=8,min_samples_leaf=2,max_features=1.0,
    random_state=42,n_jobs=-1
)
water.fit(Xtrr,ytrr)

joblib.dump(health,"models/compact_health_model.joblib",compress=3)
joblib.dump(water,"models/compact_watering_model.joblib",compress=3)
print("Models saved.")
