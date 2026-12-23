# Side Mission Markers

Standalone ViceHook plugin that adds map markers for GTA VI side missions, with native description cards on the pause map and a per-mission marker filter.

## Features

- **57 side-mission trigger spots** across **15 missions**: Skunk Apeology 101, The Final Flush, Retest Freddie's Defenses, Check Out McKittrick Farm, Gellhorn's Missing Tourists, UFO Abduction, Defeat Satan, Mushroom Trip, Scarlet Sun, Capri Cops, Bring Out the Chimp, Sisters of the Sea, President Russo's Bunkers, No Paws Clause and The Unknown Stuntman.
- **Map markers:** pink `?` markers with the mission name as their label. `Ctrl+Alt+7` toggles them on/off.
- **Native description card:** hover a side-mission marker on the pause map and the game's own tooltip card appears with the mission title and description (in the game's language: English / Spanish), like a native mission marker.
- **In-game config panel (`Ctrl+Alt+8`):** for each mission choose what to show:
  - `Closest` – only the trigger nearest to the player (refreshed while moving)
  - `All` – every trigger of that mission
  - `None` – hide that mission
  - `1..N` – only that specific trigger of the mission
  Also includes a master on/off switch. Settings are saved in `SideMissionMarkers.ini`.
- **Standalone:** no VISE, no extra menu, no other dependencies.

## Requirements

- GTA VI Xbox build 1.0.2.1 (PE timestamp `1794606036`)
- [ViceHook](https://github.com/0x000NULL/vicehook) 0.28.1 or newer (VODKA / VIctory / larp family)

## Installation

1. Install ViceHook if you do not already have it.
2. Copy `SideMissionMarkers.asi` into your `mods` folder, next to `ViceHook.dll`.
3. Start the game. The side-mission markers are added automatically.

The ready-to-install archive is `dist/SideMissionMarkers.zip` (also attached to the GitHub release).

To check that the plugin loaded, open `SideMissionMarkers.log` from the `mods` folder: it logs marker setup (for example `added 57/57`), config changes and hook errors.

## Hotkeys

| Keys | Action |
| --- | --- |
| `Ctrl+Alt+7` | Toggle side-mission markers on/off |
| `Ctrl+Alt+8` | Open/close the side-mission config panel |

In the config panel: Up/Down (or W/S, d-pad) selects, Left/Right (or A/D, Enter, pad A) changes the value, Esc/Back (or pad B) closes. The keys can be changed in `SideMissionMarkers.ini` (`side_key`, `config_key`).

## Settings (`SideMissionMarkers.ini`)

The plugin writes its settings next to `SideMissionMarkers.asi`:

- `[SideMissionMarkers] side_markers=1` – master switch for the markers.
- `[SideMissionMarkers] side_style=friendly` – blip style used for the markers (`friendly`, `safehouse`, `waypoint`, `objective`, or a hex hash). `friendly` is the default so the markers do not appear as in-world objective HUD icons.
- `[SideMissions] show_NN=...` – per-mission setting written by the config panel (`closest`, `all`, `none`, or a marker number `1..N`).

Default Show values: Skunk Apeology 101, The Final Flush and Gellhorn's Missing Tourists show the closest trigger; the rest show all their triggers.

## Uninstall

Delete `SideMissionMarkers.asi` (and optionally `SideMissionMarkers.ini` and `SideMissionMarkers.log`) from the `mods` folder.

## Support

Discord: **`_peron`**

If a marker is missing, misplaced or the config panel misbehaves, send me on Discord:

- The mod version (1.0.0) and the mission / trigger name or map location.
- What you expected vs. what the map shows (config panel screenshot if relevant).
- Your GTA VI build and loader: VODKA / VIctory / larp + ViceHook version.
- The files `SideMissionMarkers.log`, `SideMissionMarkers.ini` and `ViceHook.log` from your `mods` folder.
- A list of your other `.asi` plugins and a screenshot or short clip of the problem.

## How it works

- **Markers:** uses ViceHook's `mapMarkerAdd`, `mapMarkerSprite` (`BLIP_MISSION_UNKNOWN`, the pink `?`), `mapMarkerColour`, `mapMarkerName` and `textLabelSet` for each marker's label.
- **Description cards:** the pause map asks the game's location system for the focused blip (`_FIND_BLIP_LOCATION_AND_INDEX` / `_FIND_BLIP_LOCATION`). The plugin hooks the two internal helpers those natives wrap; for its own marker blips they answer a zone-display-info entry whose name and description text labels are temporarily swapped for the mission's own title and description and restored when any other blip is queried.
- **Config panel:** drawn through ViceHook's overlay (`drawRect` / `drawText`) and captures input with an input owner and keyboard handler. Marker adds and removals are applied on the script tick.

## Build

Requirements: Visual Studio Build Tools with the Desktop development with C++ workload.

```bat
build.bat
```

The output is `bin\SideMissionMarkers.asi`.

## Credits

- Side-mission trigger coordinates: GTABase GTA VI map data
- ViceHook by 0x000NULL

## License

MIT. See [LICENSE](LICENSE).
