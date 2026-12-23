# Traffic population (`DataBase/AIConfig.xml`)

## Scope and sources

An independent C++ reader (library `tdur_traffic_config`) handles traffic density, vehicle mix by zone and both distributions in `Euro/Bnk/DataBase/AIConfig.xml`, plus the bank name of each traffic vehicle. The file from the player's copy was opened read-only. The repository contains no game data. The test writes its own text.

## Encoding

`AIConfig.xml` (39 336 bytes in the copy) is not plain text. It uses exactly the same decoding as the `.db` tables ([database.md](database.md)), 32-round XTEA in CBC mode with the first block as the initial value and the same public format constant read from the audited executable. The result starts with `<?xml version="1.0" encoding="ISO-8859-1"?>`. The client calls `decode_database_resource` then `TrafficConfig::parse`.

## What the reader reads

The root is `AICONFIG` (attribute `version`, 7 in the copy). Only the following elements are interpreted. Others must be well formed and are counted.

| Element | Attributes | Meaning |
| --- | --- | --- |
| `VEHICLE_REPARTITION` | `nb_zones` | Must equal the number of `ZONE` elements |
| `ZONE` | `nb_traffic_per_lane_kilometer` | Zone density |
| `ZONE/VEHICLE` | `database_id`, `frequency` | Vehicle and weight in the zone |
| `SPEED_DISTRIB/POINT` | `val`, `freq` | Speed factor and weight |
| `SECDIST_DISTRIB/POINT` | `val`, `freq` | Retained but unused |

Measurements on the copy (02/12/2026) show 6 zones of 34 vehicles each, densities of 0, 4, 4, 4, 3 and 4, with 27, 27, 29, 24, 17 and 23 vehicles of nonzero weight and IDs from 2001 to 2034. `SPEED_DISTRIB` has 8 points with factors from 0.83 to 1.66. `SECDIST_DISTRIB` has 8 points from 0 to 1. Other sections (`VEHICLE_PHYSICS`, pedestrians, pursuers, police, offenses, opponents) are not read.

## What the binary confirms (readable code beyond `0x6DD000`)

- The string `%sDataBase/AIConfig.xml` is at VA `F0BD2C` with references at `7B9A79`, `969725` and `97595C`.
- Two routines, `976850` and `9784D0`, reference the attribute names (`VEHICLE_REPARTITION` `F0BC60`, `nb_zones` `F0BC54`, `nb_traffic_per_lane_kilometer` `F0BC2C`, `database_id` `F0BC18`, `frequency` `F0BC0C`, `SPEED_DISTRIB` `F0BB74`, `SECDIST_DISTRIB` `F0BB50`).
- In `976850`, the assembly shows the zone count at `config+83C` and zones starting at `config+1C4` with stride `0x114`. For each zone, float `zone+110` is formatted and passed with the name `nb_traffic_per_lane_kilometer`. A loop over `0x22` (34) records of 8 bytes then passes integer `+4` under `database_id` and float `+0` under `frequency`. The game thus holds 34 slots per zone, as seen in the file.
- The population object's debug display shows “Lane Length of Roads inside” (float `+164`, string `F0EB54` referenced at `91785A`) and “Actual/Wanted (Traffic)” (`+188`, `+18C`, string `F0EBC0` referenced at `9177FB`). The calculation of the desired count has not been reconstructed.

## Traffic vehicle bank

Readable routine `9AB590` forms `%sVehicules\Traffic\%s%s.bnk` (string `F04DF0`, pushed at `9AB6EC`) from two text fields in a car record (stride `0x1F8`), then checks that the file exists (`9A4FE0`) before keeping it. In `TDU_CarPhysicsData`, rows with `ID_Car` 2001 to 2034 have a `Car_Model` (“Compact”, “Suv”, “Bus” and others) and a `Car_Version` (“1” to “6”). Joining them yields exactly the 23 banks present in `Vehicules/Traffic`, each for a single ID. The other 11 IDs (Fullsize2 to 4, Compact4 and 5, Minivan2, Pick_Up2 and 3, Truck4, Bus2 and 3) have no bank in the copy. `traffic_model_names` joins the fields. The client skips and lists missing banks, following the game's existence check. The link between the two fields in `9AB590` and those columns is an observed match. It has not been established from the code.

## Declared policies

- Weighted draw (`pick_weighted`) takes the first cumulative weight exceeding `u x total`. The game's draw has not been reconstructed.
- Distributions are treated as discrete weights on `val`. Their original form (discrete or piecewise) is unknown.

## Rejections

Malformed document (unclosed tag, repeated or unquoted attribute, text outside the root, control byte), missing or wrong root, missing required attribute, invalid number (including decimal comma) or negative number, `nb_zones` inconsistent with zone count, exceeded budgets. Only trailing NULs (at most one block) are allowed after the decoded text.

## Tests

CTest `pc_traffic_config` (target `traffic_config_test`) covers synthetic text, trailing NULs, counting uninterpreted elements, rejections, all truncations, weighted draws and bank names from a synthetic table and text (missing ID, duplicate row, unusable name).
