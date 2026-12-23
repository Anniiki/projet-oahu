# Native client inspection vehicle model

## Status of the new policy behind a port

Module `tdur_drive_vehicle` in `include/tdur/physics/drive_vehicle.hpp` and `src/physics/drive_vehicle.cpp`. **This is not the game's vehicle simulation.** The game integrates vehicles using Havok and its own tyre and transmission code. None of that has been reconstructed in the repository. See [retail_physics_owner.md](retail_physics_owner.md) and [fixed_physics_timer.md](fixed_physics_timer.md) for the timing that has been reconstructed. The integrator remains missing. This model stands in behind explicit interfaces so the native client can drive on loaded terrain.

- `GroundPort` returns ground height and normal under a point or an empty result outside the loaded ground. The client connects it to the terrain field ([terrain_field.md](terrain_field.md)).
- `VehicleGeometry` holds wheel centres and radius measured by the client on the `D_RIM_*` nodes of the vehicle read from the copy.
- `VehicleTuning` holds inspection constants except for fields sourced below.
- The gearbox uses the project's existing `AdaptiveAutomatic` policy ([adaptive_automatic.md](adaptive_automatic.md)) unchanged for forward gears.

Once reconstructed, the original integrator will replace this model behind the same ground, input, pose and telemetry ports.

## Values from the copy and its measurements

| Field | Value | Source |
| --- | --- | --- |
| `red_line_rpm`, `power_rpm` | 6 600, 5 700 | `Red_Line` and `Power_RPM` for TT_Cpe_QS in `TDU_CarPhysicsData`, recorded by the mod during a test |
| `gear_ratios` | 3.357, 2.087, 1.469, 1.108, 0.850, 0.700 | `Gear_ratio_1..6` from the same row and measurement |
| Wheel centres | Measured at load time | `D_RIM_FL/FR/RL/RR` nodes in `TT_Cpe_QS.3DD` (x = ±0.725, y = 0.113, z = +1.105 and -1.218 in model space, [native_driving_client.md](native_driving_client.md)) |

The rolling radius is not read. The rim bank has no tyres and the centres are only 0.113 above the model origin. The client uses `--wheel-radius`, otherwise the centre height if plausible (0.15 to 0.8), otherwise **0.32 m for inspection**. It reports the choice. The centre of mass is 0.50 m above the wheel bottoms in the design pose regardless of origin height.

Mass (1 400 kg), torque (320 N·m at 4 000 rpm), final drive (3.9), reverse, 50/50 distribution, brakes, grip (1.05), cornering stiffness, suspension (32 kN/m, 2.9 kN·s/m), drag and inertias are **inspection values** chosen for plausible behaviour. They were neither read from the database nor attributed to the game. Reading the full TT row in `TDU_CarPhysicsData` (final drive, torque, weight) requires the format constant read from the executable after verifying its hash (`read_database_asset_key`). This version did not read it.

**These values now serve only as defaults** for `VehicleTuning` and the client's `--inspection-tuning` mode. The client takes the selected car's row, torque curve and tyres (`car_tuning`, [car_tuning.md](car_tuning.md) and [car_physics.md](car_physics.md) for the data). The model accepts a **full-load curve** (`torque_curve`, 2 to 64 points, strictly increasing engine speeds, finite nonnegative torques with at least one nonzero value). It interpolates torque linearly, uses the first torque below the first point and zero beyond the last point and at redline. With a curve, idle < torque <= power < redline is no longer required. Only the inspection shape needs that order. Without a curve the calculation remains bitwise identical.

## Model

The axes point right (x), up (y) and forward (z). Positive yaw turns +z towards +x as in `world::yaw_translation`. A rigid body (centre of mass position, orientation matrix, linear and angular velocities, inertias of a box enclosing the wheels) rests on four contacts.

- **Suspension** measures compression from the model's design position. A spring preloaded to a quarter of the weight keeps the body at design height at rest. There is a damper and a bump stop beyond 9 cm. The wheel lifts when rebound exceeds preload. Force follows the ground normal.
- **Tyres** generate lateral force from slip angle (speed floor 3 m/s), limited by grip. The friction ellipse limits drive force. Near rest a static impulse replaces slip force.
- **Brakes, rolling resistance and engine braking** apply impulses that bring contact speed towards zero without overshooting, limited by remaining grip. There is no creep at rest and the handbrake holds on a slope.
- **Engine** torque follows a piecewise curve (55% at idle, full torque from 4 000 to 5 700 rpm, 75% at redline), with redline cut-off, clutch slip when moving off and a 0.2 s torque cut during shifts.
- **Gears** use `AdaptiveAutomatic` for forward ratios. Pressing Y/B selects sequential manual shifting until the next stop. Downshifts exceeding redline are rejected. Holding the brake for 0.25 s at rest engages reverse. The brake then accelerates backwards and the throttle brakes. Throttle at rest returns to first. These are project choices.
- **Steering** limits angle with speed (0.60 rad divided by `1 + v/22`) and turns at 2.6 rad/s.
- **Integration** uses semi-implicit Euler at the supplied step (1/90 s in the client). If a wheel exceeds its bump stop by more than 4 cm on steep terrain, position is corrected with no downward velocity.

Inspection safeguards were added after measurements on Oʻahu (an early version landed upside down after a jump, see [native_driving_client.md](native_driving_client.md)). None is a game rule.

- Wheel load is capped at four times static load. Deep compression in one step no longer launches the body. Position correction lifts it instead.
- Ground more than 0.5 m above the wheel bottom counts as an obstacle (a wall or a height jump between tiles like those measured at some edges). It applies no spring force or position correction and counts towards `obstacle_wheels`. None occurred on the measured route.
- **Righting assistance** below three grounded wheels uses critically damped correction of the body's vertical axis towards upright in pitch and roll only (angular frequency 3 rad/s). It is absent with three or four contacts.

Modern rejection rules apply. If any wheel lacks ground, the step returns `outside_ground`, clears velocities and leaves the body in place. Placement without ground is rejected. Nonfinite or out-of-range input and steps outside (0, 0.1] s are rejected without changing anything.

## Tests

CTest `drive_vehicle_inspection_model` (target `drive_vehicle_test`) uses synthetic ground.

- Creation checks cover zero radius, front wheels behind the rear ones, swapped left and right, redline below peak power speed, ratios rejected by `AdaptiveAutomatic` and nonfinite mass.
- After 5 s at rest on flat ground the car stays still without drift, within 3 mm of design height, with four contacts.
- At full throttle there is no slowdown outside shifts. Engine speed stays bounded, 0 to 100 km/h takes 3 to 12 s, at least four gears engage, travel stays straight and drag limits top speed.
- Braking from 90 km/h takes 20 to 60 m. The brake then the handbrake hold the car still.
- Right and left turns check yaw direction, four grounded wheels and front wheel angle.
- On a 10% grade the body follows the slope, the handbrake holds and the car rolls back when released.
- Tests cover reverse, return to first, manual shifts, redline protection and automatic mode resuming at rest.
- Ground edge rejection leaves zero velocities and a stationary body. The car crosses a 6 cm step and passes a 4 m spike without a jolt, counting it as an obstacle. Checks also cover rejection of invalid input without side effects, bitwise determinism, matrices and pose blending (66 checks).

CTest `native_drive_loop_frame_rates` (target `native_drive_loop_test`) runs the full loop, fixed-step pump, vehicle, camera and terrain field over synthetic 768 m hills. It runs 2 700 physics steps in 30 s with no edge rejection and four grounded wheels for over 90% of steps. Results are bitwise identical at 24, 60, 144, 500 and 1 000 frames per second and with irregular frames of 1 to 46 ms.

These tests constrain a policy. They do not describe the game's cars. See [native_driving_client.md](native_driving_client.md) for measurements in the Oʻahu zone.
