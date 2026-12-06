# Panda Breath Guidelines

This file supplements the repository root `AGENTS.md` for `products/breath/` and the heater UI screens under `ui/src/`. Read `products/breath/README.md` for the source map and `products/breath/API.md` for the wire contract.

## Core Device Jobs

The Panda Breath performs three jobs inside an enclosed 3D printer:

1. **Chamber heating:** Warm the chamber up to 60 °C for warp-prone filaments (ABS, ASA, PC, PA). Heating runs automatically during a print or manually before a print.
2. **Air filtration and purge:** Recirculate chamber air through the HEPA and carbon filter when the bed passes 30 °C (default). Clear fumes for 300 s (default) after the print ends.
3. **Filament drying:** Run a timed drying cycle while the printer is idle. Presets cover PLA (55 °C, 12 h), PETG (60 °C, 12 h), and custom (40-60 °C, 1-99 h).

## Primary Heater UI Use Cases

Evaluate changes to the Heater page (`ui/src/screens/Heater.tsx`, `ui/src/parts/HeaterDial.tsx`) against these user workflows.

### Printer Idle

When no print runs, the user opens the Heater page to prepare for a print, finish a prior print, dry filament, or maintain the device.

| Use case | User goal | Required UI information and actions |
| --- | --- | --- |
| **Preheat before a high-temp print** | Warm the chamber to 45-55 °C before starting ABS, ASA, PC, or PA. Auto waits until a print starts and the bed passes 70 °C (default). | Switch to **On** and set the target temperature. Watch chamber temperature rise on the dial and graph. |
| **Dry a filament spool** | Dry a spool in the chamber, check remaining time on an active cycle, or stop drying early. | Switch to **Dry** and select PLA, PETG, or Custom (40-60 °C, 1-99 h). Start drying, monitor temperature and time left, or stop drying. |
| **Wait for purge or cooldown** | Confirm that post-print fume purge and heater cooldown have finished before opening the enclosure door. | Read **Purging** or **Cooling down** status, remaining time, and chamber temperature. Allow selecting **Off** to stop early. |
| **Confirm Auto readiness or shut off** | Verify Auto is armed and linked to the printer. Turn the unit off when unused. | Check mode (**Auto** vs **Off**), printer link status, and loaded material preview. Switch between **Auto** and **Off**. |
| **Maintain filter or clear a fault** | Reset filter hours after installing a new filter, or clear a latched safety fault. | Read filter hours or due alert. Select **Reset filter usage** (requires heater and fan off), or select **Off** to clear a fault. |

### Printer Printing

During a print, Auto should run without user intervention. The user opens the Heater page to confirm safe behavior, diagnose heating or filtration decisions, or override the mode.

| Filament or print state | Firmware behavior in Auto | User goal | Required UI information and actions |
| --- | --- | --- | --- |
| **Low-temp filaments** (PLA, PETG, TPU) | Runs the filter fan above 30 °C bed. Never heats by default (`heat: false`) to prevent heat creep and clogs. | Confirm the heater is off, chamber temperature is safe, and filtration is active. Optionally stop the fan for open-door printing. | Show **Filtering** (not Heating), chamber temperature, and material status (`Does not heat`). Allow switching to **Off**. |
| **High-temp filaments** (ABS, ASA, PC, PA) | Filters above 30 °C bed and heats above 70 °C bed to the material target. Defaults: ABS/ASA 45 °C, PA 50 °C, PC 55 °C. The On target (`heater.target_c`) does not limit Auto. | Confirm the chamber reaches and holds the material target, check stability, change the material target in Settings if warping occurs, or start heat earlier. | Show chamber temperature vs. effective target, bed activation progress, and the temperature graph. Link to material temperatures or switch to **On**. |
| **Multi-material prints** | Locks heating off for the print if any filter-only material appears (`job_lock`). Otherwise holds the lowest target among materials observed in the print. | Understand why Auto stopped heating or holds a lower target than the currently active filament. | State the lock or reduced target clearly. Let the user accept the safeguard or override with **On**. |
| **Unknown, third-party, or external spool** | Fails safe to filter-only because unrecognized material (`other`) defaults to `heat: false`. Missing metadata also blocks Auto heat. | Understand why Auto is not heating an external spool (for example ABS or ASA) and start heating for this print. | Show `Material unknown` or missing-data reason. Allow switching to **On** with a manual target or opening material and printer settings. |
| **Pause, printer error, stale link, or fault** | Holds heat on pause (keeps filtering) and blocks heat after a printer error until re-armed. Holds on >60 s stale data and latches off on faults. | See immediately why heating stopped and resume safely or shut down. | Surface the status reason with a direct action (**Resume heating**, **Printer**, or **Off**). |

## UI Design Constraints

- Keep **Off** explicit and always usable, including when a fault is latched.
- **Off means off.** Off stays off until a person picks a mode, also across a restart, a power cut, and a firmware update. The firmware saves the operating state (`selected`, `enabled`, a running drying timer) and restores it at boot (`breath_owner_restore`). A change from Home Assistant, stock `/ws`, or the panel keys is the same as a change in the web UI. Never add a path that turns a unit on without an operator command.
- **Show that Off took effect.** After Off the filter fan cools the heater for a fixed 60 s (`BREATH_BLOWER_POSTRUN_US`). The pressed Off key breathes and a ring drains with `cool_left_s`, and the state reads "Cooling down" with the time until the fan stops.
- **Auto is not adjustable on the main page.** Auto heats to the configured material temperatures (Settings, Material temperatures). The On target (`heater.target_c`) applies to On only. Do not add a stepper, limit, or cap to Auto.
- **The ring holds only the chamber temperature.** Put the state word, the reason, the action, the time left, and the output chips beside the ring, where the width is. Use the horizontal space before you add rows.
- Show the operating state and reason first. The user must see at a glance whether the unit is heating, filtering, waiting, purging, cooling down, held, or faulted.
- Match visible controls to the active mode and filament state. Avoid implying Auto will heat when the printer is idle or printing a filter-only material.
- Keep user-facing wording aligned with vendor terminology and the copy rules in root `AGENTS.md`. Do not use "policy", "tray", or "job" in UI copy; say "print", "spool", and "AMS 1 slot 3".
