# Car physics data in game files

## Status

Modules `tdur_car_physics` (`include/tdur/assets/car_physics.hpp`, `src/assets/car_physics.cpp`) and `tdur_car_physics_catalog` (`include/tdur/game/car_physics_catalog.hpp`, `src/game/car_physics_catalog.cpp`), with utility `tdur_inspect_car_physics`. **This is a data reader.** It does not reconstruct the simulation. Values keep their stored scale. Units appear only when indicated by a column name or measurement. Nothing here establishes how the original simulation (Havok and the game's vehicle code) uses them. [car_tuning.md](car_tuning.md) describes the client inspection model's policy for using them.

All sources were opened read-only in the local game copy. No bytes from them were copied into the repository. Tests use only invented data (`tests/fixtures/car_physics_fixture.hpp`).

- `DataBase/DB.bnk` contains `TDU_CarPhysicsData.db` (211 rows, 103 fields) and `TDU_Rims.db` (212 rows, 16 fields), XTEA resources decoded in memory ([database.md](database.md)).
- `DataBase/DB_<language>.bnk` contains `TDU_CarPhysicsData.<language>` with token text (`Car_File_Name`, `Drive` and others).
- `Vehicules/<car>.bnk` contains torque curve member `<car>.btrq`.
- `Physics/tires.bnk` (4 096 bytes) contains six tyre models `tire1` to `tire6` with extension `.bpjka`, 384 bytes each.

## Format constant without hashing the image

`read_database_asset_key_window_b99f38` checks the file size (16 797 696 bytes) and reads only the sixteen bytes at file offset `0xB99F38` (VA `0xF99F38`, section `.data`, [database.md](database.md)) from the executable. Unlike `read_database_asset_key` it computes no whole-image hash. Hashing would read the protected region at VA `0x401000` to `0x6DCFFF`, file offsets `0x1000` to `0x2DCFFF` according to the section table. The constant is accepted only if it decodes `TDU_CarPhysicsData` into a valid table of that name (`CarPhysicsCatalog::load`). It is never written or printed. The read buffer is cleared.

## Chassis columns in `TDU_CarPhysicsData`

`read_stored_car_chassis` complements `read_stored_car_drivetrain` ([database.md](database.md)). Names and symbols must match exactly. Missing or duplicate columns, mismatched symbols and malformed numbers are rejected. The following fields are read.

| Group | Columns (symbol) | Unit |
| --- | --- | --- |
| Identity | `REF` (x), `ID_Car` (i), `Default_Rims` (r, REF in `TDU_Rims`) |  |
| Dimensions | `Width`, `Lenght`, `Height`, `Track_Front`, `Track_Back`, `WheelBase`, `OverHang_Front`, `OverHang_Rear` (i) | mm for `Width` and `WheelBase`. On the Alfa GT the mod measured them in metres, equal to database values divided by 1 000. Other units inferred by analogy, unmeasured |
| Brakes | `Brakes_Dim_Front`, `Brakes_Dim_Rear` (i), `Brake_Balance` (i) | Unknown |
| Suspension | `Ride_Height_*`, `Ride_Height_Max_*`, `Suspension_Lenght_*`, `Suspension_Rate_*`, `Damper_Rate_*` (i) | Unknown |
| Mass, aerodynamics, steering | `Gravity_Center_Length`, `Gravity_Center_Height`, `SteerLock`, `Transmission_Primacy` (i), `Cx_Length`, `Cx_Height` (f) | Unknown |
| Coefficients | `coef_grip`, `coef_overturning`, `coef_accel`, `coef_brake`, `Handling`, `coef_suspension`, `coef_sharpness` (i) | Unknown |
| Published figures | `Acceleration_0_100_kmh`, `Top_Speed_kmh`, `t0_to_1000m_sec`, `Braking_100_0_kmh` (f) | As named, comparison only |

`Red_Line` is an engine speed in rpm. The mod verified `|[car+0x4C4] - Red_Line x 2 pi / 60| <= 0.5` rad/s in memory on the Alfa GT, SLK_55 and TT_Cpe_QS. The names `Weight_Kg`, `Torque_Nm` and `*_RPM` include their units.

The TT_Cpe_QS row (`ID_Car` 236) gives 1 439 kg, 240 `Power_bhp` at 5 700, 320 N·m at 3 600, redline 6 600, six ratios from 3.357 to 0.7, final drive 4.235, four-wheel drive, tracks 1 528 and 1 528, wheelbase 2 429, width 1 764, height 1 346, `Cx_Length` 0.4008, `Brake_Balance` 60 and `Transmission_Primacy` 40. Published figures are 5.9 s, 250 km/h and 26.6 s for a kilometre.

**Shared rows.** Several rows share a `Car_File_Name` (tuning variants including Alfa_GT_SP, SLK_55, Viper_SR, 350Z_Nismo and Murc_Cpe). In that case the catalogue rejects a name alone and requires `ID_Car` (`find`).

**Drivetrain.** The `Drive` tokens have the following meanings in `DB_FR.bnk` and `DB_US.bnk` (French labels translated). `55356917` means rear-wheel drive / "Rear Wheel Drive" (152 rows), `54356917` means 4 driven wheels / "4WD" (52), `56356917` means front-wheel drive / "Front Wheel Drive" (5), `58356917` means all-wheel drive / "Integral traction" (1) and `57356917` reads "??" (1). `Transmission_Primacy` is 30, 40 or 45 on seven rear-wheel-drive rows, ruling out front torque share. Its meaning remains unknown.

## Tyres in `TDU_Rims`

`read_stored_rim` reads `REF`, `Largeur_Front`, `Hauteur_Front`, `Diameter_Front` and their `_Rear` counterparts (i). The values resemble a tyre designation (width in mm, aspect ratio in %, rim in inches). The TT default rim gives 265, 40, 18 at the front and 235, 40, 18 at the rear. `row_of_reference` joins `Default_Rims` to its row and rejects missing or duplicate references.

## Torque curve `.btrq`

Of the 101 available car banks named by the table (113 rows), 99 contain a `<car>.btrq` member, all except `Default` and `Default_Bike`. Its encoding matches `.db` files (XTEA, CBC chaining, same constant, [database.md](database.md)). The plaintext contains a DWORD `n`, then `n` little-endian float32 pairs (engine speed, torque), then 4 to 44 uninterpreted bytes (observed, `trailing_bytes`). In the copy `n` ranges from 11 to 38.

Units of rad/s and N·m make the curve agree with the same car's columns. The TT has 22 points from (0, 45.0) to (788.7, 0). Peak torque is 320.8 N·m at 377.3 rad/s or 3 603 rpm, against `Torque_Nm` 320 at `Torque_RPM` 3 600. Peak power is 177.2 kW at 597.1 rad/s or 5 701 rpm, against `Power_RPM` 5 700. Of 111 rows with both bank and curve, peak torque is within 1% of `Torque_Nm` for 98 and within 2% for 101. Peak torque speed is within 1% of `Torque_RPM` for 102 and within 5% for 105. Peak power divided by 735.5 W (metric horsepower) differs from `Power_bhp` by a median 0.17%, compared with 1.23% using 745.7 W. The column follows metric horsepower. No conversion is derived from this. Tuning variants (Alfa_GT_SP 294 and 295, SLK_55 255, Viper_SR 251 to 253, 350Z_Nismo 249 and 250) share the stock curve despite higher `Torque_Nm`. Mas_GT (320.1 N·m at 4 001 against 344 at 3 000), CLS_55_AMG (speed 3 658 against 4 000) and SKY_Rst (230.3 against 220) differ without variants. How the game applies tuning to the curve is unknown.

The reader applies modern limits independent of game tolerance. It rejects fewer than 2 or more than 256 points, data shorter than `n`, 64 or more bytes after the points, nonfinite, negative or non-increasing speed or speed above 5 000 rad/s, nonfinite or negative torque or torque above 100 000, and curves with no positive torque.

## Tyre models in `Physics/tires.bnk`

A twenty-byte header contains the 17 characters `PACEJKA TIRE FLE ` and three NULs. Then come 91 float32 values named by offset, `value_14` (20 000 for `tire1` to `tire5`, 60 000 for `tire6`), eleven values at `0x18`, fifteen at `0x44` and two tables of 32 values at `0x80` and `0x100`. `tire2`, `tire3` and `tire4` are identical. Outside the protected region the executable's `.data` section contains `%sPhysics/tires.bnk` (VA `0xF27918`) followed by "Install Pacejaka Tire models".

**Tentative identification only.** The eleven values at `0x18` and fifteen at `0x44` for `tire1` through `tire5` each fall in the usual range for the corresponding coefficient of the 1989 Pacejka formula, longitudinal b0 to b10 then lateral a0 to a13 (for example a first term around 1.4 to 1.5 for shape and a third around 1 100 to 1 300 for friction times 1 000). The data read do not show what the tables do, how the coefficients are used or which model belongs to which car. This work does not use these tyres in the model.

## Catalogue

`CarPhysicsCatalog::load(executable, bank root, language)` reads the constant, `DB.bnk` and `DB_<language>.bnk` and keeps each accepted row's drivetrain, chassis, resolved name and tyres. Rejected rows are counted (`refused_rows`) without guessing. `find(name, ID_Car)` selects the row by ASCII case-insensitive name. `torque_curve(bank, name)` decodes the curve in the car bank. The local copy yielded 210 rows out of 211. The rejected row (Edonis, no bank in the copy) contains `0,732` in integer column `OverHang_Rear`. Two other malformed cells (`Displacement` "6,1", `Quarter_Mile_kmh` "0,108,2") are in columns the reader ignores.

## Tests

- CTest `car_physics_data_reader` (target `car_physics_test`) checks synthetic chassis rows (decimal comma and point, raw columns), rejections (missing or duplicate column, different symbol, malformed number, wrong table), tyres and references, curves (peaks, trailing bytes, twelve rejections, synthetic XTEA-CBC encoding, different constant) and tyre models (offsets, header, size, infinite value).
- CTest `car_physics_catalog` (target `car_physics_catalog_test`) checks selection by name and `ID_Car`, counting rejected rows, a token with no text, tyre joins, reading the sixteen-byte window in a synthetic file and its rejections, and reading a curve from a synthetic KNAB bank.
- The local copy was checked with `tdur_inspect_car_physics --game-dir <copy> --car TT_Cpe_QS --bench --points` and `--all --bench`. See [car_tuning.md](car_tuning.md) for results.
