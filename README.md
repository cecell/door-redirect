# DoorRedirect

An SKSE plugin that changes where load doors lead, from text files, with no patch plugin. A rule names a door
reference and a destination (an interior cell or a worldspace, plus x, y, z). When the player or an NPC goes through
that door, they arrive at the rule's destination instead of the door's teleport marker. No navmesh finalizing, no
moved markers, and the rule can check the load order first.

Requires SKSE and Address Library. Supports Skyrim AE 1.6.1170 and 1.7.104 (and no other game version: the plugin
installs nothing there, writes the reason to its log and shows one notification after a save loads; doors work normally).
Each patch site is also checked at startup; where one doesn't match, doors stay vanilla and the log says so.

## Rule files

Every `Data\SKSE\Plugins\DoorRedirect\*.json` is read once the game's data is loaded, in alphabetical order.
`//` and `/* */` comments are allowed.

```json
{
	"rules": [
		{
			"name": "Inn back door to the cellar",
			"door": "0x0001A2B3|Skyrim.esm",
			"when": "loaded(\"Open Cities Skyrim.esp\") && !loaded(\"Other.esp\")",
			"doorPosition": [23320.47, -44530.21, -8.25],
			"tolerance": 2,
			"minZ": -30000,
			"who": "all",
			"to": {
				"cell": "WhiterunBanneredMare",
				"position": [-125.1, -1101.7, 68.0],
				"angle": 90,
				"placement": "navmesh"
			}
		}
	]
}
```

| key | required | meaning |
|---|---|---|
| `door` | yes | The door reference: `"<form ID>\|<plugin>"`. The form ID may be 1-8 hex digits with or without `0x`; a load-order byte is ignored. Must be a load door (one with a teleport). |
| `to.cell` | one of | An interior cell: `"<form ID>\|<plugin>"` or its editor ID. |
| `to.world` | one of | A worldspace for an exterior destination (`"Tamriel"`, `"0x3C\|Skyrim.esm"`); the position picks the cell. |
| `to.position` | yes | `[x, y, z]` in the destination's coordinates. |
| `to.angle` | no | Facing in degrees, clockwise from the world's north: 0 north, 90 east. The same number the Creation Kit shows as a reference's Z rotation and the console's `player.getangle z` prints. Default 0. Indoors the compass follows the cell's north marker, so it can read differently: the Bannered Mare's marker is turned 270 degrees, so `90` shows as south there. |
| `to.placement` | no | How the point is used; see below. Default `navmesh`. |
| `name` | no | A label for the log. |
| `when` | no | A condition on the load order (below). Default: always. |
| `doorPosition` | no | Where the door is expected to be. If the door is elsewhere, the rule does nothing (the setup isn't what the rule was written for). |
| `tolerance` | no | How far from `doorPosition` the door may be, in units, on each axis. Default 2. |
| `minZ` | no | A door below this height is ignored (e.g. dropped to -30000 to hide it). Default -30000. |
| `who` | no | `"all"` (default), `"player"` or `"npcs"`. |

A rule is also ignored while its door is deleted.

**File order.** Rule files and patch files are sorted character by character, ignoring case, with `_` before everything else. It is lexicographic, not "natural" number order: `_`, `1`, `11`, `2`, `44`, `5`, `A` (so `11` comes before `2`, and `10` before `9`). `dr list-patches` numbers the patch files in this order. Name files with this in mind (e.g. `01_`, `02_` for fixed positions).

**Which entry wins.** For each door the FIRST valid entry wins. Files are read in this order: the JSON files
(alphabetical), then the `_DOOR.ini` patch files (alphabetical, below); within a file, top to bottom. An entry is
valid when its conditions are true and everything it names exists (the plugins are loaded, the door and the
destination cell are found, the door is a load door). An invalid entry is skipped and logged with the reason, and the
next entry for the same door is tried. So put a `Door-Conditional` entry above a plain `Door` entry for the same
door, or the plain one will always win.

### Conditions (`when`)

- `loaded("Name.esp")`: the plugin is active in the load order (any extension; names ignore case).
- `crc("Name.esp") == 0x1A2B3C4D` (or `!=`): the plugin file in `Data` has this CRC-32, the value LOOT and xEdit
  show. A missing file never equals any CRC. Only plugins named in a `crc(...)` are read, once per game session.
- `true`, `false`, `!x`, `x && y`, `x || y`, and parentheses. `&&` binds tighter than `||`.

Example: `(loaded("A.esp") || loaded("B.esp")) && !loaded("C.esp") && crc("A.esp") == 0x1A2B3C4D`

### Placement

| value | what happens |
|---|---|
| `navmesh` | What every door does: the game moves the arrival point to the nearest navmesh nearby (if there is navmesh there). |
| `exact` | Exactly `position`. Outdoors the game still raises you if you would be under the terrain. |
| `ground` | Outdoors: x, y as given, on the terrain (the game's landscape height there). Indoors: on the first floor below the point. |
| `safe` | On the floor under the point if it is on the navmesh and there is room for a body there (nothing inside the terrain, no wall or object within ~32 units, ~128 units of headroom). Otherwise the nearest spot that passes both, searching rings up to 512 units around and the nearest navmesh triangles up to 2048 units away. Otherwise the navmesh snap. The navmesh is what catches a point inside a building's or a rock's closed shell: the room inside looks clear, but no navmesh goes there. Cells with no navmesh at all are judged on collision alone. |

For the player, `safe` (and `ground` indoors) is done once the destination has finished loading, still behind the
loading screen. An NPC is first put at the navmesh snap of the point. The spot is fixed once it is loaded there:
straight away if the destination is loaded, otherwise when the NPC's 3D loads, for example when you follow it
through. An NPC that has moved more than 128 units away from that point by then is left alone.

## Patch files (`_DOOR.ini`)

A shorter format, written by the `dr` console commands below or by hand. Files live in `Data\DoorRedirect\` and are named
`<patch name>_DOOR.ini` (UTF-8 or ASCII). They are read once the game's data is loaded, after the JSON files, in
alphabetical order, line by line. A line whose first non-blank character is `;` is a comment; blank lines are ignored;
keys (`Door`, `Door-Conditional`, `Door-Navmesh`) ignore case; spaces around `=`, `|` and each field are ignored.

```ini
; Whiterun: the back door of the Bannered Mare leads to the cellar
Door = 0x16072~Skyrim.esm|23545.00|-44728.00|-74.30|0x9712~Skyrim.esm|90.00|-5.00|navmesh

; only with Open Cities Skyrim and not with Foo.esp; put this ABOVE the plain entry for the same door
Door-Conditional = {
    IS:Open Cities Skyrim.esp|
    NOT:Foo.esp|
    NOT-CRC:1A2B3C4D~Bar.esp|
    0x1A2B3~Skyrim.esm|100|200|300|edid:WhiterunBanneredMare~Skyrim.esm|SW
}
```

`Door = <door>|<x>|<y>|<z>|<destination cell>[|<angle>[|<tilt>[|<placement>]]][|who:<all|player|npcs>][|prompt:<text>]`

| field | meaning |
|---|---|
| `<door>` | `0x<hex>~<plugin file>`: the form ID relative to the plugin that defines the door reference (an ESL plugin uses its `0x000`-`0xFFF` IDs), or `edid:<editor id>~<plugin file>` (reference editor IDs only exist in game with po3's Tweaks). Must be a load door. |
| `<x>\|<y>\|<z>` | The arrival point (numbers). |
| `<destination cell>` | The same two forms, naming an interior cell or a worldspace. An interior cell sends the actor into that interior; a worldspace sends it outside, to the cell at the position. An exterior cell is accepted too (it means its worldspace). The game creates an exterior cell only when its area loads, so DoorRedirect asks the game for it when the rules are read (at start and on `dr reload`), at the grid of the entry's position: the cell must be at that position, in a worldspace defined by the cell's plugin or its masters. If it is found the entry works from the first use. If not (the position is outside that cell, or no such cell), the entry waits for the area to load and the door works normally until then; the log says which. Naming the worldspace is still the simplest, and `dr write-patch` writes it for an exterior destination. |
| `<angle>` | Optional. Facing: a number in degrees (world heading, clockwise from north as the CK and `player.getangle z` show it: 0 north, 90 east), or a compass letter `N NE E SE S SW W NW` (any case). A letter means what the player's compass shows, so indoors it is relative to the cell's north marker. (0.9) Or `door-away` / `door-facing`, optionally with a door (`door-away:0x16072~Skyrim.esm`): see "Door-facing angles" below. Default 0. |
| `<tilt>` | Optional. View tilt in degrees as `player.getangle x` prints it (negative looks up). Default 0 (level). Player only. |
| `<placement>` | Optional: `navmesh` (default), `exact`, `ground` or `safe`, as in the table below. |

An optional field may be left empty to take its default: `...|<cell>|||exact`.

**Named fields (0.7).** After the positional fields (and after any empty ones) an entry may carry fields of the form
`<key>:<value>`, in any order (key ignores case, the value is trimmed). A field is named if it comes after the fifth field and
starts with a known key and `:`; an unknown key is a parse error (the entry is skipped and logged), and a positional field after
a named one is an error too.

| named field | meaning |
|---|---|
| `who:all` / `who:player` / `who:npcs` | Who the entry moves (default `all`), as `"who"` in a JSON rule. A `player` entry never changes NPC routes. `dr write-patch` writes `who:` only when it is not `all` (see `dr set-who`). Example: `Door = 0x16072~Skyrim.esm|1|2|3|0x9712~Skyrim.esm|||who:npcs` |
| `prompt:<text>` | (0.7b) The text the player's door prompt and the map tooltip show for this door instead of the destination's name (see "Door prompt" below). The text may contain `:`, `%` and `;` but not `|`; leading and trailing spaces are dropped; an empty `prompt:` means no prompt (automatic). `dr write-patch` writes it when `dr set-prompt` set one. INI patch files only (JSON rules have no prompt). Example: `Door = 0x16072~Skyrim.esm|1|2|3|0x9712~Skyrim.esm|||prompt:Down to the cellar` |

`Door-Conditional = { ... }` (hand-written; `Door = { ... }` works too) puts conditions in front of an entry, each followed
by `|`. The braces may span lines; newlines after a `|` are fine; comment lines inside are skipped.

| condition | true when |
|---|---|
| `IS:<plugin>` | the plugin is loaded |
| `NOT:<plugin>` | the plugin is not loaded |
| `IS-CRC:<crc>~<plugin>` | the plugin is loaded and its file's CRC-32 is `<crc>` (8 hex digits, `0x` optional) |
| `NOT-CRC:<crc>~<plugin>` | the opposite (also true when the plugin is not loaded) |

All conditions must hold (AND). At most 10 per entry; more is an error and the entry is skipped. The first field that
isn't one of the four condition kinds starts the normal entry.

A bad entry is skipped and logged (file, line, reason); the entries around it still work. Patch entries apply to the
player and to NPCs unless `who:` says otherwise.

### Door-facing angles (0.9)

The `<angle>` of a `Door`, `Door-Conditional` or `Door-Navmesh` entry can be `door-away` or `door-facing`, so the player arrives looking exactly
perpendicular to a door instead of along a heading you had to measure:

| angle | the player faces |
|---|---|
| `door-away` | away from the door, as if they had just walked out of it |
| `door-facing` | the door |
| `door-away:<door>` / `door-facing:<door>` | the same, for the named door: `0x<hex>~<plugin>` or `edid:<editor id>~<plugin>` as for the entry's own door |

- **Which door:** the named one; else the **nearest load door** to the arrival point, within 1024 units, in the cell the player arrives in (outdoors also the
  world's persistent cell and the eight cells around). It uses the door map that `dr check` builds and the loaded cell's own references. No door found:
  facing 0, one line in the log, and `dr check` notes it where it can tell (the named door isn't in memory; the destination interior has no load door).
- **Direction:** the door's plane is perpendicular to the door reference's rotation `z`, so the plane's normal is `(sin z, cos z)` or its opposite. For `door-away`
  the normal that points from the door to the arrival point is used (so the model's own orientation doesn't matter) and the heading is that normal's
  compass heading, clockwise from north; `door-facing` is the opposite heading. An arrival exactly on the door's plane uses the model's own +Y.
- **When:** at the end of the player's move, once the destination's cell is loaded, from where the player then stands. For a `Door-Navmesh` entry whose
  triangle was not known yet it waits until the player has been moved to the triangle. **NPCs are not turned:** they arrive on an AI thread before the
  cell is loaded, so they keep the heading they always had (0), as with an entry that has no angle.
- Only patch files take it; the JSON rules' `angle` stays a number. The tilt field still works.
- `dr set-facing door-away|door-facing|<degrees>|<letter>|current` sets the angle of the entry being built (see the commands below).

### Door-Navmesh (0.8): a destination from a navmesh triangle

Writing a patch by hand is easier when the destination is a navmesh triangle: no x, y, z, no cell, no rotation maths.

```ini
; the back door of the Bannered Mare: arrive on triangle 12 of that navmesh, which must be USSEP's version of it
Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:USSEP.esp
```

`Door-Navmesh = <door>|<navmesh>|<triangle>|winner:<plugin>[|<angle>[|<tilt>[|<placement>]]][|who:<all|player|npcs>][|prompt:<text>]`

| field | meaning |
|---|---|
| `<door>` | As for `Door`. |
| `<navmesh>` | The NAVM record: `0x<hex>~<plugin file>` (the form ID relative to the plugin that adds it), or `edid:<editor id>~<plugin>` (navmeshes have no editor IDs in the game's own data, and the editor ID is only known while the navmesh is loaded, so write the form ID). `dr navm-check` prints it. |
| `<triangle>` | The triangle's index in the navmesh, a whole number from 0 to 65534. `dr navm-check` prints it. |
| `winner:<plugin>` | **Required**, always the fourth field. The plugin whose version of the navmesh you counted the triangle in. Another mod's override of the same navmesh can add, delete and renumber triangles, so the entry is only used when the **winning** override (the one in effect in this load order) comes from this plugin. A missing `winner:` is an error. |
| `<angle>`, `<tilt>`, `<placement>`, `who:`, `prompt:` | Exactly as for `Door`, in the same order (empty positional fields can be skipped with `|`). The placement default is `navmesh`. |

Braces and several lines work as for `Door` (`Door-Navmesh = { ... }`). The entry competes for its door like any other: in file order, the first valid one wins.
`Door-Navmesh` has no conditions yet: it can't be written as `Door-Conditional`, and conditions in front of it are an error.

What it does:

- The destination is the navmesh's own cell (an interior), or its worldspace (an exterior): the game's navigation data (NAVI) knows it for every
  navmesh from the start. The navmesh must be listed in the winning NAVI, and both its plugin and the `winner:` plugin must be loaded.
- The arrival point is the **centroid** of the triangle (the mean of its three corners, height included). Then the placement applies as usual
  (`navmesh`, the default, is the game's snap from that point, which leaves a point on the navmesh alone).
- (0.9) The triangle is read **from the plugin file at start**: when the game's data has loaded (and on `dr reload`) a worker thread opens each `winner:`
  plugin once (from `Data\<plugin>`, so it also works under Mod Organizer 2's virtual file system), reads the navmesh's record (its vertices and triangles) with
  [skqe](https://github.com/cecell/skyrim-query-engine), the plugin reader linked into the DLL, and gives the answer back to the game's main thread. It takes
  a fraction of a second (about 0.13 s to open `Skyrim.esm`, a few ms per navmesh; the log has the times); the game doesn't wait for it, and until the answer
  arrives the entry waits as in 0.8. Nothing extra is installed: the one piece of skqe's catalog this needs is built into the DLL.
  - The record must be in the `winner:` plugin (as its own record or an override). If it isn't there, is deleted there, the triangle doesn't exist, is deleted, or
    points at a vertex that isn't there, the entry is invalid with the reason (`dr check` reports it as a problem, the door's next entry is used).
  - If the file can't be read (missing, damaged, a navmesh given by editor ID), the 0.8 way is used: see the next point.
  - The file can't tell which plugin wins in this load order, so when the navmesh's cell loads DoorRedirect still checks the game's own navmesh: its last
    source file must be the `winner:` plugin (`navmesh 0x.. is overridden by X.esp (winner must be Y.esp); its triangles may be renumbered`), else the entry is
    turned off for the session and the door's next entry is used (a warning in the log). It also compares the centroids and warns if they differ.
- Without the file (the read failed, or its answer hasn't come yet) the triangles of a navmesh are only in memory once its cell has loaded, so the entry is *pending*
  until then. At that moment DoorRedirect checks the winner, that the triangle exists (`navmesh 0x.. has N triangles; triangle M doesn't exist`) and is not
  deleted, and caches the point for the rest of the game. A failed check logs the reason, turns the entry off for the session (`dr check` reports it as a problem)
  and the door's next entry is used instead; `dr reload` tries again.
- While pending: **NPCs** use the door normally (logged once). The **player** is sent to the navmesh's cell at the navmesh's approximate location from
  the navigation data, and moved to the triangle's centroid once that cell has loaded (at the end of the move, or when the cell reports it has loaded).
  The planner, the travel estimates and the door prompt ignore a pending entry, as they do a pending exterior cell.
- If the navmesh's cell is loaded when the rules are read (for example `dr reload` while you stand there), it resolves at once.

`dr door-info` and `dr list-entries` show the entry (navmesh, triangle, winner, and the point once it is known); `dr check` covers it.
To find the numbers: stand on the spot you want and run `dr navm-check`; it prints
`navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner: USSEP.esp)` and the same as fields to paste after the door (`0x7A2B1~Skyrim.esm|12|winner:USSEP.esp`).

## The `dr` console command

Open the console (`~`) and type `dr help`. Since 0.6 the commands that change things (patch, add-door, set-destination,
write-patch, toggle, ...) only work when `bEnableEditing = 1` in `DoorRedirect.ini` (see "Editing switch" below); the
reading commands always work. Everything is held in memory only: an unfinished patch is lost when you leave
the game (loading a save keeps it). To build a patch entry:

1. `dr patch MyPatch` (or `dr list-patches`, then `dr patch --3--`): choose the file `Data\DoorRedirect\MyPatch_DOOR.ini`.
   It needn't exist yet.
2. Stand in front of a load door and `dr add-door`. Either click the door in the console first (select it), or select
   nothing: then close the console and activate or walk through the door. It is not used; you come back to where you
   stood and the door is registered. (`dr cancel` stops waiting.)
3. Go through to where the door should lead, stand where you want to arrive, facing the way you want to face, and
   `dr set-destination`.
4. `dr write-patch [note]`. The entry is added to the file (with the note as a comment line) and takes effect
   at once; the file is rewritten atomically. If an earlier entry for that door wins, the game tells you which.

| command | what it does |
|---|---|
| `dr patch <name>` / `dr patch --<n>--` | Choose (or start) the patch file `<name>_DOOR.ini`. `--<n>--` is line n of the last `dr list-patches`. Every command that takes a patch name drops a trailing `_DOOR` or `_DOOR.ini` (any case), so the suffix is never doubled. |
| `dr list-patches [<page>\|next\|prev]` | List the patch files, 20 per page, numbered, each followed by its number of entries, for example `2. MyPatch        (3 entries)`. |
| `dr list-plugins [<filter>] [<page>\|next\|prev]` | (0.11) List the plugin files (.esp, .esm, .esl) in `Data`, 20 per page, numbered, each marked `[loaded]` or `[not loaded]`; `<filter>` is part of a name. |
| `dr scan-plugin <file>` / `dr scan-plugin --<n>--` | (0.11) Check one plugin of `Data`, loaded or not, against your patches and rate the load doors it adds or changes (see "Scanning plugins" below). Writes a report. Not an editing command. |
| `dr scan-plugins [all\|unloaded\|loaded]` | (0.11) Scan every plugin in `Data` (default all; the five base game masters are skipped). One report, worst plugin first. |
| `dr open-report` | (0.11) Open the last scan report in your default editor. |
| `dr cancel-scan` | (0.11) Stop a running scan (it stops after the plugin it is reading). `dr cancel` mentions it while a scan runs. |
| `dr list-entries [<file>] [<page>\|next\|prev]` (alias `entries`) | (0.6) List the entries of a patch file, numbered in file order, ON or OFF (see "Entries" below). |
| `dr toggle [<file>] --<N>--` (aliases `entry-toggle`; `dr entry-on`, `dr entry-off`) | (0.6) Switch entry N of a file on or off (see "Entries" below). |
| `dr door-info [<door>]` (alias `door`) | (0.6) Everything known about a door (see "Door info" below). |
| `dr tp-door-dest [<door>] [force]` (alias `tp-arrival`) | (0.6) Go to where a door drops the player, check the spot and go back if it is unsafe (see below). |
| `dr whereami` (alias `where`) | (0.6) Worldspace, cell, position, angles, navmesh triangle (0.8: and the plugin that won that navmesh) and the game's date and time. |
| `dr check [<file>]` | (0.7) Check the active entries, or every entry of one patch file (`<file>` = name or `--<n>--`), for problems (see "Patch checks" below). Not an editing command. |
| `dr refresh-risks [<file>] [--<N>--]` | (0.10, editing) Write the `; DR-RISK` comment lines above the entries of a patch file (default: the open patch; all entries, or entry N) again from today's rules (see "Risky doors" below). |
| `dr set-prompt [<text>]` | (0.7b, editing) The door prompt text of the entry being built: `DR: Prompt for this entry: "<text>".` With no text it goes back to automatic (`DR: Prompt for this entry: automatic (the destination's name).`). `dr write-patch` writes it as `prompt:<text>` and loads the entry (nothing is written for automatic), then resets it to automatic; `dr status` and `dr print-dest` show it. Text containing `|` (or a control character, or longer than 120 characters) is refused. A pair of double quotes around the whole text is dropped. |
| `dr set-who all\|player\|npcs` | (0.7, editing) Who the entry being built applies to. `dr write-patch` writes it as `who:<value>` (nothing for `all`) and then resets it to `all`; `dr status` and `dr print-dest` show it. |
| `dr enable-editing` / `dr disable-editing` | (0.7) Turn editing on until you quit the game without touching `DoorRedirect.ini`, and off again (see "Editing switch"). Listed in `dr help` only while editing is on. |
| `dr add-door` | Register the selected load door, or (nothing selected) the next load door you use. Also saves where you stand. If a door is already registered it only says so; run the command again (as the very next `dr` command) to replace it. When the door is registered, it tells you if the open patch file already has entries for it. |
| `dr print-door` | Show the registered door. |
| `dr deregister-door` / `dr dereg-door` | Forget the door (run it twice to confirm). |
| `dr tp-to-door` | Go back to where you stood when you ran `dr add-door`. |
| `dr set-destination [force]` (`set-dest`) | Register where you stand (cell, position, facing, tilt). Refuses a spot more than 100 units above the ground (run it again to take the recommended z instead) or off the navmesh, unless `force` is given. A forced destination is written with placement `exact`. |
| `dr set-facing door-away\|door-facing\|<degrees>\|<letter>\|current` | (0.9) The angle of the entry being built (needs a registered destination; `set-destination` starts with your heading): `door-away` / `door-facing` (also `door-away:<door token>`) are worked out on arrival, a number is degrees, `N`...`NW` a compass letter, `current` your heading and tilt now. `dr print-dest` and `dr status` show it, `dr write-patch` writes it. |
| `dr conflicts [<door>]` (aliases `conflict`, `check-conflict`, `check-conflicts`, `conflict-check`, `conflict-checks`) | List every patch file that has entries for a door, with the number of entries: the door given (`0x<hex>~<plugin>` or `edid:<edid>~<plugin>`), else the selected one, else (nothing selected) the next load door you use (you go back to where you stood, nothing is registered; `dr cancel` stops waiting). Only one of this and `dr add-door` can be waiting at a time. |
| `dr open-file <name>` / `dr open-file --<n>--` | Open the patch file in your default editor. |
| `dr navm-check` | Is this position on a navmesh triangle (and how far away is the nearest one)? (0.8) On a triangle it also prints `navmesh 0x..~X.esm triangle N (winner: Y.esp)` and the fields to paste into a `Door-Navmesh` entry. |
| `dr print-dest` | Show the registered destination. |
| `dr dereg-destination` / `dr dereg-dest` | Forget the destination (run it twice to confirm). |
| `dr tp-to-destination` / `dr tp-to-dest` | Go to the registered destination. |
| `dr write-patch [note]` (aliases `patch-write`, `write`) | Append the entry to `Data\DoorRedirect\<name>_DOOR.ini` (the command adds `_DOOR.ini` itself), with a `; DR-RISK` comment line above it for every risk found at the door (0.10), and reload the rules. Afterwards door and destination are cleared; the patch stays chosen. |
| `dr cancel` | While waiting for a door (add-door or conflicts): stop waiting. Otherwise (run twice) end the patch: clears patch, door and destination. |
| `dr reload [<name>\|--<n>--]` | Re-read every rule file, or only the patch file `<name>`. All files are checked first: if any has an error, every error is printed (file, line, reason), the reload is refused and the current rules are kept. A patch file that was loaded before and is gone is reported, and its entries stop being used. It does not change routes NPCs have already planned: use `dr replan`. |
| `dr replan [all]` | Make the selected NPC (or, with `all`, every loaded NPC except the player and the dead) plan its route again now, so a changed rule is used at once. `dr reload` alone doesn't change a route an NPC already planned; `dr replan` does. |
| `dr status` | Patch file, door, destination, whether a door capture is waiting. |
| `dr help` | The command list. |

Whenever a door and a destination are both registered, every entry for the same door in ALL patch files whose destination is in the same interior cell or worldspace and within 300 units (3D) is reported as `*An entry for this door already exists ...* See line# N` (with the file name if it is not the open patch). Informational only; nothing is blocked.

If a patch is still open when you load a save, a reminder is shown (console and a notification) a moment after the loading screen closes: which patch, whether a door and a destination are set, and whether the patch file has disappeared in the meantime.

Any other `dr` command between the two runs of a "run it again" command cancels the confirmation.

### Entries (0.6)

`dr list-entries [<file>]` numbers every `Door` / `Door-Conditional` / `Door-Navmesh` entry of a patch file (1-based, in file order,
switched-off entries included):

```
DR: Entries in 'MyPatch' (3):
1. line 2  ON  Door  0x16072~Skyrim.esm -> 0x9712~Skyrim.esm (23545.00, -44728.00, -74.30)  ; Bannered Mare back door
2. line 5  OFF  Door-Conditional  0x1A2B3~Skyrim.esm -> edid:WhiterunBanneredMare~Skyrim.esm (100, 200, 300)  if IS:Open Cities Skyrim.esp, NOT:Foo.esp
3. line 11  ON  Door  0x3~Skyrim.esm -> 0x30~Skyrim.esm (7, 8, 9)
DR: Run 'dr toggle [<file>] --<N>--' to switch an entry on or off.
```

The note is the `;` comment line directly above the entry, if any. 20 entries per page (`next`, `prev` or a page number as
the last word; more than one page adds a `Page x of y` line). A page word is `next`, `prev` or digits, so a file
named like that must be given as `--<n>--`.

`dr toggle`, `dr entry-on` and `dr entry-off` take `[<file>] --<N>--`. A FILE is `--<n>--` (a line of the last
`dr list-patches`) or a patch name (a typed `_DOOR` / `_DOOR.ini` is dropped). An ENTRY is `--<N>--`, its number from
`dr list-entries`. They stack in that order: `dr toggle --2-- --5--` is entry 5 of file 2, `dr toggle MyPatch --5--` an
entry of MyPatch, and `dr toggle --5--` entry 5 of the default file: the open patch (`dr patch`), else the file the last
`dr list-entries` showed. With neither: `DR: Which patch file? Run 'dr list-patches' and give the file first, e.g. 'dr toggle --2-- --5--'.`
A wrong number: `DR: No entry number <n> in '<file>'. Run 'dr list-entries <file>' to list them.`

Switching an entry off puts `;OFF ` in front of every one of its lines (both lines of a braced entry, all of them); on
removes it. The note line above stays, nothing else in the file changes (line endings and a BOM are kept) and the file is
rewritten atomically. A `;OFF ` line is only a comment to the rules, but `dr list-entries` lists it as an OFF entry with
its number, so numbers never shift when you toggle. The change takes effect after `dr reload` and `dr replan all`:

```
DR: Entry 2 in 'MyPatch' is now on. Run 'dr reload' and then 'dr replan all' for the change to take effect.
```

(`dr list-patches` still counts only entries that are on.)

### Door info (0.6)

`dr door-info [<door>]` (`<door>` as for `dr conflicts`: `0x<hex>~<plugin>` or `edid:<edid>~<plugin>`, else the selected
door, else with nothing selected the next door you use: you go back to where you stood, the result is printed and a short
notification says so; `dr cancel` stops waiting). It prints:

- the door: token, editor ID, base form (token, name), cell and worldspace, position, rotation in degrees, load door yes or no;
- the vanilla destination from the door's teleport data: arrival marker position and rotation, the counterpart door (token,
  editor ID, cell, worldspace) and the destination cell. If the counterpart isn't in memory the destination is "not loaded";
- the navmesh at the arrival marker, twice: what the engine's own location builder says (the one the NPC planner uses; it
  works for cells that aren't loaded: navmesh, triangle, and whether that triangle exists in the navmesh when it is in
  memory) and what the loaded navmesh data says (if the destination is loaded), with "same as" / "DIFFERS from";
- the door portal check for the door and its counterpart: in the navmesh(es) of the door's own cell, the portal
  (`doorPortals`, else `closedDoors`) that belongs to the door: navmesh, triangle index, whether that index exists, and
  whether the portal's door really is this door. If no portal names it, the nearest portal within 512 units is shown with
  the door it belongs to. A cell that isn't loaded is reported as such;
- Risks (0.10): what a redirect of this door could break; see "Risky doors" below;
- DoorRedirect: the entry in use (file and line, or JSON rule), its destination, pending or not, and the planner's view
  (what the hooked far side is, with the same engine navmesh check), or "no rule". For a `Door-Navmesh` entry (0.8): navmesh, triangle, winner,
  and either the triangle's centroid and its cell, or why it isn't known yet (waiting for the cell to load, or the failed check).

### Going to a door's arrival point (0.6)

`dr tp-door-dest [<door>] [force]` (alias `tp-arrival`): the door is the argument, else the selected door, else the last
load door you went through this session; none: `DR: Select a door (or walk through one first).` The target is where the
door drops the player now: the active entry's destination if there is one, else the vanilla arrival marker. You are
teleported there first (the destination usually isn't loaded). When the move has finished, a ray from 128 units above the
target finds the floor (if that meets a ceiling more than 48 units above the target, a second ray from 24 above is used),
and the spot is checked: floor, room for a body, on the navmesh. Safe: you are put on the floor and
`DR: At the arrival point of door <token>: x:..;y:..;z:.. (on navmesh, triangle n).` Not safe: without `force` you are sent
back to where you were and `DR: The arrival point of door <token> is not safe (<reason>). Run 'dr tp-door-dest force' to go anyway.`;
with `force` you stay (the message then says "not safe: <reason>; forced").

### Where am I (0.6)

`dr whereami` (alias `where`):

```
DR: WRLD: Tamriel 0x3C~Skyrim.esm          (an interior: "WRLD: none (interior)")
DR: CELL:  0x1A26F~Skyrim.esm
DR: pos-x: 23545.12; pos-y: -44728.50; pos-z: -74.30
DR: rot-x: 0.00; rot-y: 0.00; rot-z: 90.00
DR: navm: yes, 0x4B3C~Skyrim.esm, triangle 17          (or "DR: navm: no")
DR: time: 14:05, 17 Last Seed, 4E 201
```

Editor IDs are empty when the game doesn't know them (exterior cells have none).

### Editing switch (0.6)

`[General] bEnableEditing` in `Data\SKSE\Plugins\DoorRedirect.ini` (a missing key is 0). Read at game start and by `dr reload`.
With 0 these commands answer `DR: Editing is turned off. Set bEnableEditing = 1 in Data\SKSE\Plugins\DoorRedirect.ini, then run 'dr reload'.`:
patch, add-door, set-destination, write-patch (and aliases), deregister-door, dereg-destination, toggle / entry-on /
entry-off, open-file, tp-to-door, tp-to-dest, and `dr cancel` when it would end a patch (a waiting door capture can
always be canceled). help, status, list-patches, list-plugins, scan-plugin(s), open-report, cancel-scan, list-entries, conflicts, door-info, tp-door-dest, whereami, navm-check,
print-door, print-dest, reload and replan always work. `dr help` lists the editing commands only while editing is on,
plus a line saying how to turn it on. The shipped `config\DoorRedirect.ini` has `bEnableEditing = 1` for development;
release packages ship it as 0.

Since 0.7 `dr enable-editing` turns editing on live (memory only, the INI is not changed): `DR: Editing is on until you quit the game
(DoorRedirect.ini is not changed).` It stays on through `dr reload` until `dr disable-editing` or the end of the game.
`dr disable-editing` only works when the INI itself says `bEnableEditing = 0` (as read at game start or by the last `dr reload`):
then `DR: Editing is off.`; otherwise it says that editing is on in the INI and where to change it. Both commands always work
and are listed by `dr help` only while editing is on.

### Patch checks (0.7)

`dr check` looks at every ACTIVE entry (the one that won for its door) against the current load order; `dr check <file>`
looks at every entry of that patch file, including ones another entry beat (those get the destination checks only). It
prints `DR: Checked <n> entries: <e> problem(s), <w> note(s).`, then one line per finding, and a `Door map` line saying how many load
doors DoorRedirect could see. The same check runs when the game's data is loaded and after `dr reload` and is written to
`DoorRedirect.log`; if it finds a problem, one notification `DR: DoorRedirect found <e> problem(s) in patch files. Run 'dr check'
in the console.` appears after the first save loads (after `dr reload` the same text is printed to the console). Notes alone
never notify. Findings (a, b, d and invalid entries are problems; c and pending entries are notes):

- a. `... door <token> was the last way into <cell>: nothing leads there any more (player|NPCs|both). Its residents can't get home. ...`
  The door's vanilla destination is an interior and no other load door still leads there for that audience (counting the
  vanilla links of every known load door, minus doors an active entry sends elsewhere for that audience, plus doors an active entry
  sends into it). `who:` is honoured: a `who:player` entry leaves the way open for NPCs.
- b. `... destination <cell> has no door out.` The destination interior has no load door.
- c. `... the way back from <cell> (door <door>) still comes out at <door>, which now leads to <place>. Consider an entry for <door> too.`
  The counterpart door leads back to the redirected door and has no entry of its own (once per door pair).
- d. `... names cell <cell> but its position is in cell <x,y>` An entry naming an exterior cell whose position lies in another cell
  (a note if the cell isn't known yet, so it couldn't be checked).
- e. Entries not used (plugin or door missing ...) are problems; entries waiting for an exterior cell to load are notes.

The door map is built once when the game's data is loaded and again by `dr reload`: every reference in memory whose base is a door
and that has teleport data, its linked door and that door's cell. Only references that are in memory are seen (persistent
references, and the cells that are loaded), so a way into an interior from a cell that isn't loaded is not counted;
the log line `Door map: ...` and the console line say how many doors were seen and how many had no linked door in memory. A
destination cell that is not loaded and has no known door is not reported as "no door out" (it can't be told).

### Scanning plugins (0.11)

`dr scan-plugin <file>` takes a plugin file of `Data` (loaded or not) and says what it would do to your patches and to the load doors of the game. `dr scan-plugins`
does that for every plugin of `Data`. The scan runs on a worker thread (the game keeps running); the console shows a progress line every few seconds and a summary at
the end. The data it needs from the running game (load order, your active entries and their doors and cells, the 0.7 door map, today's risk counts) is copied before the
worker starts, and plugin files are read with skqe (read only). Nothing is changed.

A plugin is read only if it has at least one of the record types CELL, WRLD, QUST, SCEN, PACK, SMQN, SMBN, SMEN, FACT, DOOR, ACTI, LCTN or NAVI (the top-level groups are
checked first). Others are listed in the summary as `nothing relevant (no CELL/WRLD/QUST/... records)`. DIAL/INFO and NPC_ are deliberately not read.

The report is `Data\DoorRedirect\Reports\scan-<plugin or all>-<yyyyMMdd-HHmmss>.txt`; `dr open-report` opens the last one. It has, per plugin:

1. **Against your patches** (a plugin that is not loaded is compared as if it were added at the end of the load order; a loaded one "as loaded"). For each active entry:
   the door or its counterpart deleted, initially disabled, moved, with another base object, with its teleport data removed or relinked; load doors added to or removed from
   the entry's origin cell, its vanilla destination or its redirect destination (the 0.7 checks, orphan and no-way-out, are run again with those changes merged into the door
   map, and only new lines are reported); the Door-Navmesh navmesh overridden by the plugin; references the plugin adds or changes near the doors (triggers with scripts, scripted
   references, references that link to a door); quests with an alias forced to a door, quest scripts holding a door, quests, scenes and story-manager Change Location nodes that
   watch the cells and locations involved, packages that name a door; scripts the plugin gives the doors' base objects.
2. **Its own load doors** (reference with teleport data, added or overridden), rated by the twelve 0.10 rules with the same names and severities, on the plugin's own
   data, worded like the `; DR-RISK` comments (`<plugin> <kind> 0x%08X <editor id>`).
3. **Summary**: per plugin the issues against your patches (and how many are high) and the doors rated high or medium, worst first; skipped plugins; errors.

What the scan cannot see: it reads no script code, so a script on a door is rated medium (events unknown), not high; it doesn't know quest progress in your save; it does not use
the winning version of data in other plugins of the load order (an override in plugin B of something plugin A defines is invisible to a scan of A); ACHR and dialogue are not read;
the 0.10 live rules are not filled from files for cells that aren't loaded (the vanilla catalogue stays).

### Risky doors (0.10)

Redirecting a load door can break whatever expects the player to use the vanilla door: a quest that forces the door into an
alias, a script on the door, a trigger box beside it, a story-manager node that starts a quest when you enter the interior.
`dr door-info`, `dr add-door`, `dr write-patch`, `dr check` and `dr refresh-risks` find these. The wiki page
[Risky doors](https://github.com/cecell/door-redirect/wiki/Risky-doors) explains every rule with examples. Spec: RISK_SPEC.md; research:
docs/research/risky-doors.md in the repository this was made in.

Twelve rules, each with a severity (high, medium, low) and a name:

| # | Rule | Sev. | Reads |
|--:|---|---|---|
| 1 | `alias-forced` | high (medium if the quest is completed) | `ExtraAliasInstanceArray` of the door (aliases holding it now); every quest's reference aliases filled by force (`BGSRefAlias` fill type forced, its reference handle) against the door's handle |
| 2 | `door-script` | high / medium / low | Papyrus scripts attached to the door reference and to its DOOR base object (the VM's attached-scripts table); the script's own event handlers from its type info (empty and native base-class stubs left out). High: an activation event (OnActivate, OnOpen, OnClose, OnLockStateChanged); medium: any other listed event, or the events can't be read; low: lock-only scripts |
| 3 | `quest-property` | high (low for `BYOH*` quests) | the object-valued properties (arrays too) of every quest's scripts, compared by Papyrus handle with the door |
| 4 | `dest-watched-location` | medium | the destination interior cell and its location: story-manager Change Location (`CLOC`) nodes and everything below them, quest conditions, alias conditions, location aliases forced to that location. Locations that are another location's parent (hold-wide) are left out |
| 5 | `trigger-near` | medium | references of the door's cell with a primitive (trigger box) within 512 units of the door that have a Papyrus script (on the reference or its base); bookshelf, house, music, FX and light scripts are left out |
| 6 | `arrival-side` | medium | rules 1, 2, 3 and 5 (and 8) for the arrival door (the counterpart); from the vanilla table when its cell isn't loaded |
| 7 | `jail-wait-marker` | medium | every crime faction's JAIL and WAIT marker against the door |
| 8 | `linked-ref-user` | low / medium | the door's own linked references, and references of its cell that link to the door; medium if the linked reference has a script or is a trigger |
| 9 | `package-target` | medium | every package whose location is "near reference" or whose target is "specific reference" against the door (a package that only names the destination cell is noise and not read) |
| 10 | `state-gated` | low | disabled, enable-state parent, owner, lock (key, level) of the door |
| 11 | `origin-watched` | medium | like rule 4 for the interior cell the door stands in (the one you leave) |
| 12 | `location-property` | medium (low for `BYOH*`) | like rule 3 for the destination's and the origin's cell and location |

Script names that don't count are in one table, `src/RiskTables.inc`: benign (`DefaultNoFollowDoorScript`, `defaultNoEnemiesFollowDoorScript`,
`*NoFollow*`, `defaultBlockActivation`, `defaultBlockFollowerActivation`), lock-only (`CWLockDuringSiegeScript`, `defaultunlockonload`) and trigger noise
(`PlayerBookShelf*`, `BYOH*`, `*Music*`, `FXCamera*`, `*Light*`).

The heavy reads (quest aliases and conditions, the story manager, quest script properties, crime factions, packages) run once, the first time a
rule needs them, and are kept; `dr reload` makes them run again. The cost is written to `DoorRedirect.log` (`Risk scans took ... ms`) and
shown once in `dr door-info`. Rules that read the cell the door stands in (2, 5, 8) need that cell loaded. When it isn't (usually the arrival
side), they fall back on a table built into the DLL from the vanilla catalogue (the script, trigger and linked-reference signals of the
vanilla, DLC and Creation Club doors: `src/generated/VanillaDoorSignals.inc`, made by `tools/gen_vanilla_door_signals.py` from the research CSV;
rerun it and rebuild to regenerate), and the finding ends with `(vanilla catalogue; the cell wasn't loaded)`.

What you see:

- `dr door-info` prints a `Risks:` section (high first), or `DR: Risks: none found (rules 1-12).`, then notes about what could not be checked.
- `dr add-door` adds `DR: Warning: this door has <n> risk(s) (<h> high). Run 'dr door-info' for details. They will be written into the patch as comments.`
  when the door has a high or medium risk (low findings are information only).
- `dr write-patch` writes one comment line per finding between the note and the entry, and one more when the new destination is an interior with
  no door out (`no-way-out`):

```
; my note
; DR-RISK high alias-forced: Skyrim.esm quest 0x00035D5F MQ201, alias "DungeonEscapeTrapDoor" is forced to this door
; DR-RISK medium package-target: Skyrim.esm package 0x000544FE MQ201PrisonerWaitByTrapDoor has this door as its location or target
Door = 0x3650E~Skyrim.esm|0x...
```

  Every parser skips `;` lines. `dr list-entries` shows `(<n> risk comments)` for an entry.
- `dr check` adds, per active entry whose door has a high or medium risk, `DR: <file> line <n>: door <token>: <h> high / <m> medium risk(s) (see the
  comments above the entry, or 'dr door-info <token>')`, and `risk comments are out of date: run 'dr refresh-risks <file>'` when the comments in
  the file differ from what the rules find now (destination-dependent rules and vanilla-table lines aren't compared, because they depend on what is
  loaded). A door that isn't in memory is summed up from its comments.
- `dr refresh-risks [<file>] [--<N>--]` (editing) rewrites the `; DR-RISK` lines above the entries (all of the open patch's, or entry N) from
  today's rules, in one safe write. Other comments, entries, line endings and a BOM stay as they were. Entries whose door isn't in memory are skipped
  (go near the door and run it again).

Limits: the script and property rules read what the Papyrus VM has attached, so a quest script the game has not instantiated yet is not seen
(its forced aliases, conditions and the story manager are read from the quest data and don't have this limit); only quest scripts are scanned for
properties, not scripts on other forms or alias scripts; trigger distance is from the door to the trigger's position, not to the edge of its box
(CommonLib doesn't describe the primitive's bounds); the destination rules (4, 6, 12) need the arrival door in memory to know the destination;
dialogue and package conditions that name the destination are noise and not read; a quest condition that names a form list of locations is not read.

## NPC route planning (0.3)

NPCs choose a route across load doors with the game's route planner, which asks every door on a possible route
"where does this door lead?" Before 0.3 that answer was always the door's original link, so NPCs could plan a trip
through a redirected door as if it still went to the old place. Since 0.3 DoorRedirect answers for the planner with the
rule's destination (cell or worldspace, and position), for rules whose `who` is `all` or `npcs` (the planner has no
actor, so a rule with `who: "player"` never changes NPC routes). The door-state checks (`minZ`, `doorPosition`,
deleted) apply as usual.

- The destination must be on the navmesh. If the planner finds no navmesh there it drops that door as a route
  (it does not fall back to the vanilla destination); the log says so once per door.
- A destination position that is not a finite number, or lies outside the world, is refused (the vanilla answer is
  kept, with a warning), because such a value can freeze the game.
- A route an NPC planned before a rule changed (for example right before `dr reload`) is kept until the NPC plans
  again. `dr reload` doesn't change it; `dr replan` (or waiting) does.
- `bPlannerHook = 0` in `DoorRedirect.ini` leaves the planner alone: NPCs still arrive at the new destination when they
  use the door, but they plan as if it led to the old one.

### Return doors

A redirect is one way. When an NPC plans a trip to a goal inside an interior X, the planner also searches backwards
from X through X's own exit door D (the partner of the door you redirected), and D still says "this leads outside, to
the redirected door L". Before 0.5 the plan could therefore walk to L, arrive at L's new destination instead, plan
again and loop.

Since 0.5 the planner looks at the right door in that backwards search. For a door D it expands there, DoorRedirect
never applies D's own rule (the plan will really walk to and use D's partner L, so D's rule says nothing about it).
It finds L from D's teleport data; if L has a rule for NPCs (`who` is `all` or `npcs`) whose destination is not D's
cell, that backwards edge is dropped (the log, with `bTrace`, says `planner (reverse): door D: entry door L is
redirected to <place>: route through it dropped`, at most once per door per 10 s). A rule with `who: "player"` never
counts. Searches that start from the NPC (forward searches) behave as in 0.3.

What is left:

- A rule on the partner door D is still worth having. The backwards edge through D is only dropped because L is
  redirected; and an NPC that uses D itself (leaving X) should arrive at the place you chose, which only D's own
  rule does. A rule for NPCs on D also changes where the forward planner thinks D leads.
- The goal is now "unreachable from that side" instead of a loop. An NPC far away who should reach X through your
  redirected door R (R leads into X) does not get a route through R yet: the backwards search only sees X's own
  doors. Making R an entry into X ("reverse entries") is not done; vanilla routes into X through other doors, if any,
  still work. Until then the NPC idles or fails to path (the game's normal behaviour for an unreachable goal).
- `bPlannerReverse = 0` switches the 0.5 handling off (the 0.4 behaviour).

At game start DoorRedirect still logs one line for every redirected door (for NPCs) whose vanilla partner has no rule
of its own: `door L redirected; its vanilla partner D_in (cell X) still leads back to L: ...`.

## Door prompt (0.7b)

The text under the crosshair when you look at a load door (and the tooltip of a door marker on the map) says what the door
leads to. For a door with an active entry for `all` or the `player` it now shows:

- the entry's `prompt:<text>` if it has one, else
- the destination's name, built as the game builds it for a vanilla door: the destination cell's full name for an interior;
  for an exterior the place name (location, else the cell's name, else the worldspace's).

The verb line ("Open", "Exit"...) and the "Locked" suffix stay vanilla. A door's own custom name (an ExtraTeleportName) is
replaced too. An entry that still waits for its exterior cell to load, or that is for `npcs` only, or whose door-state checks
refuse the door, keeps the vanilla name. `dr door-info` shows which name the player will see. `bPromptHook = 0` turns it off
(read at game start). The names are kept for the whole session, so a `dr reload` or a save load never leaves the game with a
stale one.

Create one in game with `dr set-prompt Down to the cellar`, then `dr write-patch`.

## Travel estimates (the coarse door search, 0.7b)

The game also asks every load door where it leads when it estimates a trip: NPCs travelling while the player is away, escorts,
fast-travel time, the quest-map route, the console's `CalcLowPathToPoint`. Since 0.7b those estimates use a redirected door's
new destination (world, cell and arrival position) for entries that are for `all` or `npcs`. It is separate from the NPC route
planner (which handles the NPC's own path in loaded cells). The 20 call sites inside the game's door search are hooked together
or not at all; if any does not match, none is. With `bTrace` the log gets `coarse search: door <D>: destination is <place> (rule ...)`
at most once per door per 10 s. `bCoarseSearchHook = 0` turns it off (read at game start).

## Settings

`Data\SKSE\Plugins\DoorRedirect.ini`:

```ini
[General]
bTrace = 0          ; 1 = log every use of a redirected door and why it did or didn't apply; for NPCs also where they are 1 s and 3 s after the door
bPlannerHook = 1    ; 1 = NPCs plan their routes through a redirected door to its new destination (read at game start)
bPlannerReverse = 1 ; 1 = (0.5) backwards route searches ignore an entry door whose partner is redirected elsewhere (read at game start)
bPromptHook = 1     ; 1 = (0.7b) the door prompt and the map's door tooltip show the redirect's name (read at game start)
bCoarseSearchHook = 1 ; 1 = (0.7b) travel-time and route estimates follow redirects (read at game start)
bEnableEditing = 0  ; 1 = (0.6) the commands that change things work (read at game start and by dr reload; a missing key is 0)
```

With `bTrace = 1` (0.5) the log also gets two lines (`door use before:` / `door use after:`) for every NPC use of a door that has a rule
or whose linked door has one: the actor's process level (0 high ... 3 low), its cell and that cell's cellState, whether its
3D is loaded, the destination and its cellState, and the caller's address (RVA) in the game. The +1 s / +3 s lines
show the process level and cellState too. Also with `bTrace`, `ghost door:` lines name any door animation
(SetOpenState) on the vanilla partner of a door that had a redirected NPC use in the last 5 s. These are diagnostics
only; they change nothing.

The log is `Documents\My Games\Skyrim Special Edition\SKSE\DoorRedirect.log`. Every rule file problem is reported
there with the file and rule number.

## Third-party code (0.9)

The DLL contains [skqe](https://github.com/cecell/skyrim-query-engine) (GPL-3.0, commit a4a20bf = release 0.98) and what it is built on: bsa-reader and beth-asset-metadata
(GPL-3.0) and SQLite (public domain). DoorRedirect is GPL-3.0 too. Only skqe's plugin reader and its NAVM/NVNM pattern are used, and that one pattern is copied from skqe's
catalog at build time; no file of skqe's is needed at run time. This made the DLL about 1.2 MB larger.

## Limits

- Risk checks (0.10) are hints from what is in memory; see "Risky doors" above for what they cannot see.
- See "Return doors" above: since 0.5 a backwards route through the interior's exit door is dropped when its partner is
  redirected elsewhere, but NPCs from far away do not yet route INTO the interior through your redirected door.
- A rule for NPCs makes the planner treat the door's far side as the rule's destination. If there is no navmesh
  there, the planner drops the door as a route (logged once per door), so NPCs won't path through it at all.
- Followers and the mount need nothing: when you use a door they are placed by the same navmesh snap DoorRedirect
  already replaces. (The game code that reads a door's teleport data to place followers, IDs 40656/40661/41346/37648,
  is the jail transfer, not door use; so there is no follower switch.)
- The game preloads interiors that nearby doors lead to; a redirected destination isn't preloaded, so its loading
  screen may take a little longer.
- The coarse search (0.7b) answers from the rule for NPC-or-all entries only; a `who:player` entry does not change the
  player's own travel-time and quest-route estimates (the search can't tell who asks). A route changed mid-search by
  `dr reload` can be wrong once.
- The "may this actor use this locked door" check of a locked redirected door (which reads the vanilla destination's owner)
  and any red prompt colour are not changed by DoorRedirect.
