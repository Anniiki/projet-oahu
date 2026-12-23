# Native client traffic, lanes and cars (new policy)

## What the client does

With `--traffic <maximum count>`, the driving client `tdur_drive_world` ([native_driving_client.md](native_driving_client.md)) runs cars from the game's traffic banks on the level's roads at fixed physics steps of 90 Hz.

1. Roads come from `Hawai_ROAD_MAP.IA` and `Hawai_ROAD_DETAIL.IA` in `Level/Hawai/Hawai.bnk` ([road_network_ia.md](road_network_ia.md)).
2. Population density, vehicle mix and speed factors come from `DataBase/AIConfig.xml` ([traffic_config.md](traffic_config.md)).
3. Models come from `Vehicules/Traffic/<Car_Model><Car_Version>.bnk`, named by `TDU_CarPhysicsData` and its text, assembled like the player's vehicle ([native_zone_client.md](native_zone_client.md)).
4. The lane graph uses `tdur_traffic_lanes`.
5. Cars use `tdur_traffic_flow`. Simple driving is explicitly a new policy until the original AI (`926560` and its controllers) is reconstructed.

Everything is read from the player's copy in read-only mode. `--traffic` requires `--game-dir` (resource format constant read from the audited executable). Without `--traffic` the client keeps its previous behavior.

```powershell
tdur_drive_world.exe --game-dir "<game copy>" --traffic 40 [--traffic-zone 1] [--traffic-seed n] [--traffic-speed-kmh 50]
tdur_drive_world.exe --game-dir "<game copy>" --traffic 40 --headless --autodrive --seconds 60 --output-bmp <new.bmp>
```

## What comes from the data

- The graph provides nodes, roads, start and end nodes and lanes per direction.
- Geometry comes from section Bezier chains and the center of each lane's strip in the section's cross profile (types 2 and 3).
- Lane side follows measurements on divided roads. The right of direction `(dx, dz)` is `(-dz, dx)` in game coordinates ([road_network_ia.md](road_network_ia.md)).
- Density per lane kilometer and the weight of each vehicle in the chosen zone, speed factors and their weights (`SPEED_DISTRIB`).
- Models and their length (Z extent of rendered vertices).

## Declared policies (original game rules remain unknown)

Lanes (`tdur_traffic_lanes`)

- Roads qualify when a control point lies within the loaded zone radius. Curves are sampled at most 4 m apart.
- Lane 0 is the rightmost in the direction of travel. A section with fewer strips uses its last one. Height equals curve height plus strip height in the profile.
- Junctions use a cubic Hermite connector from the end of each lane to a lane on every other road leaving the same node (same number or nearest lower number). A U-turn on the same road is allowed only at a dead end. No traffic lights, stop signs, right of way or turn restrictions are read.

Cars (`tdur_traffic_flow`)

- Desired speed equals base speed (configurable, default 50 km/h) times a factor drawn from `SPEED_DISTRIB`. Cornering is limited by lateral acceleration of 2 m/s² over a 24 m lookahead.
- The Intelligent Driver Model (1.5 m/s², 2 m/s², 2.5 m, 1.4 s) uses the distance to the car ahead (same lane or first car in the chosen next lane) and to the player when ahead within 80 m and less than 2.5 m to the side. Braking is capped at 8 m/s².
- At the end of a lane, the next lane is picked at random. At a dead end or outside the zone (radius minus 50 m), the car is placed on a free lane more than 60 m from the player.
- Car count equals zone density times selected lane kilometers, capped by `--traffic` (literal reading of the attribute name). Zone 1 is the default because the link between roads and zones is unknown.
- Draws use splitmix64 with a fixed seed. Identical launches produce identical traffic. No physical collisions occur between cars or with the player. Cars on two connectors leading to the same lane may overlap.

Presentation blends the time-stamped poses of the last two steps at presentation time (except after relocation). The model is assumed to face +Z like the TT, with +X to the left of travel in game coordinates. Its lowest vertex sits at lane height and its length midpoint at the car position. `--headless-view traffic|above|above-traffic` changes only the camera for the final headless image (inspection aid). At most 16 path changes per step are allowed. A sequence of zero-length paths ends like a dead end.

## Measurements on 02/12/2026

Game copy (PC MC 1.66 A, read-only), RX 6950 XT, 64-bit process, spot `EPH_L1A` number 0, radius 1 200, `--autodrive`.

**Data.** The road graph loaded without rejection. The checks in [road_network_ia.md](road_network_ia.md) found 0 discrepancies except for the 2 roads whose lanes differ from their end sections. The selected area contains 71 roads, 175 lanes, 331 connectors, 10 lane ends without a continuation and 92.7 lane km. Zone 1 of `AIConfig.xml` specifies 4 cars per lane kilometer, giving a target of 371 capped by `--traffic`. The client loaded 16 models (Compact1 to 3, Fullsize1, Limousine1, Minivan1, Pick_Up1, Suv1, 2, 4, 5 and 6, Taxi1, Truck3, TruckR1 and 2) and listed 11 zone IDs without banks. Model text came from `DB_US.bnk`. Loading traffic took 54 to 56 ms. The `Material2DM` reader rejects traffic model materials (15 “PAR size is outside the observed supported subset”, 1 “Material HASH does not cover the declared MAT records”). Cars are drawn in solid color with no substitute. Model extents place the origin 0.18 to 0.52 m above the lowest point. Trucks with trailers (TruckR) have an origin near the cab and the trailer extends to -9.4 m.

**Fixed steps and determinism.** Headless, 60 simulated seconds, 40 cars. All three rates of 30, 144 and 1 000 frames per second gave 5 400 physics steps, the same final image hash (`a4c6da600c7f11de`) and the same counts of 150 path changes, 17 relocations outside the zone, 0 at dead ends, 0 spawn failures, 6 479 car steps limited by a vehicle ahead and 42 by the player. Without `--traffic` the previous reference image is unchanged (`972f7e847a4fdbb6`).

**Cost of one traffic step** (after the vehicle step, timed separately)

| Cars | p50 | p99 | Maximum |
| --- | --- | --- | --- |
| 40, headless | 9.8 to 9.9 µs | 17.6 to 18.7 µs | 64 to 80 µs |
| 200, headless | 46 µs | 87 µs | 173 µs |
| 40, windowed | 23.4 µs | 37.7 µs | 128 µs |

With 200 cars there were 705 path changes and 106 relocations in 60 s. The CTest run gives 22.8 µs (p50) for 200 cars on synthetic roads.

**Windowed** (1 280 x 720, 30 s, real clock, no vsync, `--traffic 40`). The client rendered 31 392 frames (1 052 per second). Intervals at p50 / p95 / p99 were 0.988 / 1.160 / 1.222 ms with a maximum of 8.67 ms. It ran 2 700 of 2 700 expected physics steps (30.0001 active seconds). The same measurement without traffic previously gave 2 987 frames per second. Each car adds its draw calls (about 50) to every frame without batching.

**Images inspected.** A view behind the nearest traffic car and one from 45 m above (`--headless-view traffic` and `above-traffic`) show the car on the pavement, on one half of the road off the centerline, aligned with the road and resting on the surface. An off-road vehicle's spare wheel is at the back, confirming that +Z is forward.

## Limits

This traffic differs from the game's. It lacks the original AI, simulation bubble, original spawning and removal, traffic lights, police, pedestrians and collisions. The driving sample uses a left-handed view without a horizontal flip. The separate scenery check reverses X after projection. For a view towards +Z, the lane on the negative X side then appears on the right. The car transform preserves orientation in both directions. The check does not establish which end of each car model is the front. Nothing was observed in the official game. The component was tested outside it.

## Tests

CTest `traffic_lane_graph` (target `traffic_lanes_test`) and `traffic_flow_policy` (target `traffic_flow_test`) use the synthetic roads in `tests/fixtures/road_network_fixture.hpp`. They cover lanes, side, connectors, dead ends, sampling, population, fixed steps, maintaining distances, lane changes, dead ends, stopping behind a stationary player, determinism, rejections and the cost of one step.
