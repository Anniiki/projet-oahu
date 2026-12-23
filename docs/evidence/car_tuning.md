# Tuning the inspection model with car data

## Status of the new policy

Modules `tdur_car_tuning` (`include/tdur/physics/car_tuning.hpp`, `src/physics/car_tuning.cpp`) and `tdur_vehicle_bench` (`include/tdur/physics/vehicle_bench.hpp`, `src/physics/vehicle_bench.cpp`) are connected to the native client (`src/drive_world_main.cpp`) and `tdur_inspect_car_physics` utility. **The model remains the inspection model** ([drive_vehicle.md](drive_vehicle.md)). The game's vehicle simulation has not been reconstructed. Only inspection values for which car data ([car_physics.md](car_physics.md)) supplies the quantity are replaced. Each field records its source.

## Mapping

| Model field | Source | Origin |
| --- | --- | --- |
| `mass_kg` | Data | `Weight_Kg` (30 to 20 000) |
| `red_line_rpm` | Data | `Red_Line` (1 000 to 30 000) |
| `gear_count`, `gear_ratios` | Data | `Nb_Gears` (1 to 7), positive strictly decreasing `Gear_ratio_n` values followed by zeros |
| `final_drive` | Data | `Final_Drive_Ratio` (0 to 20) |
| `torque_curve` | Data | Bank `.btrq` curve, speed converted from rad/s to rpm (x 60 / 2 pi), at most 64 points |
| `peak_torque_nm` | Data | Curve maximum, otherwise `Torque_Nm` without a curve |
| `torque_rpm`, `power_rpm` | Data | `Torque_RPM`, `Power_RPM`, used only for the inspection shape without a curve |
| `front_drive_share` | Data | `Drive` token, 1 for front drive, 0 for rear drive. **Inspection** (0.5) for four-wheel drive because the data omit the split |
| Rolling radius | Interpretation | Tyre designation from `Default_Rims`. Diameter x 25.4 / 2 + width x aspect ratio / 100 (mm), unloaded radius on the driven axle or mean of both axles for four-wheel drive |
| `drag_n_per_m2s2` | Interpretation | 0.5 x 1.225 x `Cx_Length` x `Width` x `Height` (m). Interpret `Cx_Length` as drag coefficient, frontal area as width x height and air density at sea level. **Off by default** (`drag_reading`, `--drag-reading`), see measurements. Otherwise inspection (0.42) |
| `front_brake_share` | Interpretation | `Brake_Balance` / 100 |
| Brakes, grip, cornering stiffness, suspension, efficiency, steering, inertias, idle, clutch | Inspection | Original inspection model |

An **interpretation** is a declared reading of a column whose meaning in the original simulation has not been reconstructed. Data-only mode (`CarTuningOptions::readings = false`, client option `--strict-data`) omits it. Suspension, centre of gravity and steering columns and coefficients (including `coef_grip`) are unused because their units are unknown ([car_physics.md](car_physics.md)).

The module rejects out-of-range data or tuning that `DriveVehicle::create` rejects with nominal geometry from the car's track widths and wheelbase (a motorcycle with track under 0.5 m is rejected). Tuning notes compare the curve with columns (`Torque_Nm`, `Power_bhp`).

## Native client

By default the client reads the catalogue from the copy ([car_physics.md](car_physics.md)), selects a row by the bank name in `--vehicle` (`--car-id` distinguishes rows with the same name), decodes the bank's curve and tunes the model. Tyres supply the radius unless `--wheel-radius` is set. `--strict-data` keeps only data and `--inspection-tuning` keeps the earlier inspection values. Any rejection (unaudited copy, missing or ambiguous row, rejected tuning) leaves inspection values in place. The JSON report records this in `car_data` (`status`, fields with sources, notes). `--db-language` selects the text bank (default `us`).

## Straight-line bench

`full_throttle_bench` uses infinite flat ground, a standing start, full throttle, the project's automatic gearbox and a fixed 1/90 s step for 180 s. It measures 0 to 100 km/h and standing kilometre times (interpolated between ticks) and top speed, considered stable if the gain over the last 10 seconds is below 0.5 km/h. Bench geometry uses database tracks and wheelbase with wheel centres one radius above ground (`bench_geometry`). Radius is 0.32 m (the client's inspection fallback) except in interpretation mode. This project benchmark compares settings of one model. It is not a game procedure.

## Measurements

The local copy was opened read-only. The game was never launched. Interpretation mode below is the client default, using data, tyres, brake balance and inspection drag.

### Three-car bench

| Car | Tuning | Radius (m) | 0-100 km/h (s) | 1 000 m (s) | Top speed (km/h) |
| --- | --- | --- | --- | --- | --- |
| TT_Cpe_QS | Inspection | 0.32 | 5.68 | 25.29 | 255.1 |
|  | Data only | 0.32 | 5.78 | 25.73 | 246.5 |
|  | Data and interpretations | 0.3286 | 5.80 | 25.76 | 247.7 |
|  | Including interpreted drag (0.583) | 0.3286 | 5.87 | 26.29 | 217.9 |
|  | Published figures |  | 5.9 | 26.6 | 250 |
| Alfa_GT | Inspection | 0.32 | 5.67 | 25.28 | 255.1 |
|  | Data and interpretations | 0.3126 | 7.40 | 26.84 | 247.5 |
|  | Published figures |  | 6.7 | 26 | 243 |
| F430_Cpe | Inspection | 0.32 | 5.67 | 25.28 | 255.1 |
|  | Data and interpretations | 0.3411 | 4.61 | 21.87 | 310.0 |
|  | Published figures |  | 4.0 | 21.65 | 315 |

All top speeds stabilised. With inspection values all cars run the same bench (there was only one setting). With car data the TT gains 0.12 s over 0-100 and loses 7.4 km/h in top speed, the Alfa (front drive) loses 1.7 s over 0-100 and the F430 (rear drive) gains 1.1 s and 55 km/h, limited by redline (8 499 rpm in sixth).

### 102-car bench

With `--all --bench`, 113 rows have banks in the copy, 111 have curves and 102 can be tuned. Nine motorcycle rows (track below 0.5 m), `Default` (no curve, `Power_RPM` equal to redline) and `Default_Bike` are rejected. The table shows relative differences from published values in the same row. Positive time means slower, positive speed means faster.

| Tuning | Median 0-100 | Mean absolute 0-100 difference | Median top speed | Mean absolute top speed difference | Median 1 000 m (16 cars) |
| --- | --- | --- | --- | --- | --- |
| Inspection | +20.5 % | 32.0 % | -9.9 % | 13.4 % | +16.7 % |
| Data only | +9.1 % | 17.3 % | -0.4 % | 7.6 % | -0.1 % |
| Data and interpretations | +7.6 % | 16.9 % | +0.5 % | 6.6 % | -0.1 % |
| Including interpreted drag | +8.6 % | 17.3 % | -7.1 % | 8.3 % | +0.2 % |

**Interpreted drag** (`Cx_Length` x width x height) moves top speed further from published figures, so it is off by default (`CarTuningOptions::drag_reading`, client option `--drag-reading`). The notes retain its value. Published figures are for comparison only. No setting is adjusted to reach them. The 0-100 time remains slower than published (grip, efficiency, clutch and shifts use inspection values).

### Native client on Oʻahu

At spot `EPH_L1A` each `tdur_drive_world --headless --autodrive --seconds 60` run produced 5 400 physics ticks with no steps outside the ground, no obstacles and no rollovers.

| Test | Radius (source) | Distance (m) | Top speed (km/h) | Shifts | Ticks on 4 wheels |
| --- | --- | --- | --- | --- | --- |
| TT, `--inspection-tuning` | 0.32 (inspection) | 756 | 109.5 | 21 | 4 446 |
| TT, `--strict-data` | 0.32 (inspection) | 929 | 110.4 | 16 | 4 067 |
| TT, default | 0.3286 (tyres) | 989 | 109.1 | 16 | 3 888 |
| TT, `--drag-reading` | 0.3286 (tyres) | 963 | 108.6 | 15 | 4 120 |
| TT, default, virtual pad | 0.3286 (tyres) | 1 079 | 109.1 | 10 | 3 746 |
| Alfa_GT, `--inspection-tuning` | 0.153 (nodes) | 1 017 | 110.4 | 20 | 3 849 |
| Alfa_GT, default | 0.3126 (tyres) | 817 | 97.3 | 12 | 4 528 |
| F430_Cpe, `--inspection-tuning` | 0.1689 (nodes) | 983 | 113.8 | 24 | 3 864 |
| F430_Cpe, default | 0.3410 (tyres) | 1 201 | 125.0 | 14 | 3 216 |

- `--inspection-tuning` reproduces the earlier headless 144 frames per second run bit for bit (same distance, contacts and final image hash).
- The default gives bitwise identical results at 30, 144 and 1 000 frames per second (fixed 90 Hz step).
- The earlier scripted driver peaks around 110 km/h. These runs show that driving with data holds up on terrain. The bench measures performance.
- For the Alfa and F430 the earlier radius rule (`D_RIM` node height if between 0.15 and 0.8 m) gave 0.153 and 0.169 m, half their tyre radii. Their model origins are above ground. Interpreting tyre sizes corrects the radius for any car.
- One-second images of the stationary Alfa show the body 0.16 m higher with the tyre radius than with 0.153 m. Tyres are not drawn, so the visual accuracy of this height remains unverified.
- None of these tests ran in game. The original simulation was neither run nor compared.

## Limits

Behaviour remains that of the inspection model. Grip, tyres, suspension, brakes, efficiency and shifting do not come from the data. The Pacejka tyre models are read but neither assigned nor used. Four-wheel-drive torque split, units of suspension and coefficient columns and the effect of tuning variants on the curve remain unknown. Measurements compare settings of the same model with each other and published database figures. None measures the game.

## Tests

- CTest `car_tuning_mapping` (target `car_tuning_test`) checks field sources, curve conversion, data-only mode, drag off by default and recorded, four drivetrain layouts, radii, notes, ten rejections and the curve in the model (stronger than the inspection shape, determinism, five curve rejections).
- CTest `vehicle_bench_straight_line` (target `vehicle_bench_test`) checks geometry, standing start to stable top speed, ordering by mass and drag, determinism and rejections.
- CTest `drive_vehicle_inspection_model` and `native_drive_loop_frame_rates` remain unchanged and pass. Without a curve the original inspection model is intact.
