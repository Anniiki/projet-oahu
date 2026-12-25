# Steering wheel, pedals and shifter: setup, commands, learning

Module `tdur_wheel_map`: `include/tdur/input/wheel_map.hpp`,
`src/input/wheel_map.cpp`, tests `tests/wheel_map_test.cpp` (CTest
`wheel_map_setup`), `tests/wheel_assistant_test.cpp` and
`tests/wheel_devices_test.cpp`, 25 December 2026.

**New policy**, not a reconstructed routine. The module opens no device: it
receives states and returns commands. `wheel_devices` reads devices through
DirectInput, the launcher's Wheel page writes the setup and the mod uses it
in game. That last part is not published here yet. It was seen in the game on
25 December 2026 with a simulated wheel only: steering, pedals, clutch, gate
shifter and paddles. Nothing has been tried with a real steering wheel yet.

## Why

The game splits each axis into two halves (path read on the secondary
executable). A pedal resting at one end of its travel gives one half only the
end of its travel. A separate USB pedal set or shifter is an additional
device. The mod therefore composes a single wheel from this setup.

## Rules

- An axis is read from its value at rest to its value at full travel. An
  inverted pedal, or two pedals sharing one axis, keeps its full travel.
- Nothing is deduced from the brand. The file keeps the vendor and product IDs
  and an index, never a serial number.
- Before its first movement, a pedal may be reported at mid-travel by its
  driver: it counts only once seen near rest, and again after unplugging.
- Missing device: command released. Two gears at once: neutral.
- Strict file parsing: an unknown keyword, an out-of-range value, a command
  given twice, an undeclared device or two commands on the same input rejects
  the whole file.
- Axis learning: at least one quarter of its range, then return below 20% of
  travel, still for 250 ms. A held pedal is not complete. Steering starts from
  the exact center, not from where it was released; its axis is excluded when
  searching for pedals.
- Button or D-pad: the first new press; a gear already engaged does not count,
  nor does a diagonal.

These thresholds (20%, 250 ms, 2% at the end of pedal travel) are chosen, not
measured on hardware.
