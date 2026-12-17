# Dataset generator

Place `generate_dataset_v5_v6.py` here (the two-stage generator, seeded with `np.random.default_rng(42)`).

Running it must reproduce `../data/plant_dataset_v6.csv` bit for bit:

```
python generate_dataset_v5_v6.py
```

The labelling rule and all parameters it uses are described in the paper (Section IV-E, Table IV).
