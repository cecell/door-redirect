#pragma once

#include "Checks.h"
#include "PatchFile.h"
#include "PluginScan.h"
#include "Rules.h"

// The rules as they apply to this game session: loaded once the game's data is loaded, and again by `dr reload` /
// `dr write-patch`. The hooks run on AI threads, so the rules live in an immutable snapshot that is swapped whole.
namespace Game
{
	// Settings from Data\SKSE\Plugins\DoorRedirect.ini ([General] bTrace, bEnableEditing).
	bool Trace();

	// [General] bEnableEditing (0.6; a missing key = 0): the editing commands of `dr` work only when it is 1. Read at game start
	// and by `dr reload` (RefreshSettings).
	bool EditingEnabled();
	void RefreshSettings();

	// 0.7: `dr enable-editing` turns editing on in memory only (the INI is not changed); it survives `dr reload`. EditingFromIni is what
	// the INI itself says (bEnableEditing = 1 as read at game start or by the last `dr reload`).
	bool EditingFromIni();
	void ForceEditing(bool a_on);

	// Data\DoorRedirect (patch files, *_DOOR.ini).
	std::filesystem::path PatchDir();

	// What the last LoadRules found.
	struct Summary
	{
		std::size_t files{ 0 };    // rule files read (JSON + INI)
		std::size_t entries{ 0 };  // entries that parsed
		std::size_t doors{ 0 };    // doors redirected
		std::size_t skipped{ 0 };  // entries not used (condition false, not found, shadowed ...)
	};

	// Reads every Data\SKSE\Plugins\DoorRedirect\*.json, then every Data\DoorRedirect\*_DOOR.ini (alphabetical), checks
	// conditions, resolves forms; for each door the first valid entry wins. Logs a summary and swaps the snapshot in.
	Summary LoadRules();

	// `dr reload`: what happened. Nothing is replaced when `refused` (a parse error), so the current rules stay.
	struct ReloadReport
	{
		bool                     refused{ false };
		bool                     notFound{ false };  // ReloadPatch: no such patch file, now or before
		std::vector<std::string> errors;  // every parse error (file, line, reason) of the files read
		std::vector<std::string> gone;    // patch names (JSON: file names) loaded before and missing now
		Summary                  summary;
		std::size_t              fileDoors{ 0 };  // ReloadPatch: doors the reloaded file's entries redirect now
	};

	// Parses every rule file first; if any has an error nothing changes. Else rebuilds the rules like LoadRules.
	ReloadReport ReloadAll();

	// Reloads one patch file (name without suffix) and rebuilds with the other files' entries as they were.
	ReloadReport ReloadPatch(const std::string& a_name);

	// At kDataLoaded: listens for cells finishing their load, which resolves patch entries whose destination was an exterior
	// cell that did not exist yet when the rules were read (they wait as "pending"; a pending entry is also tried when its
	// door is used and on every reload).
	void InstallCellEvents();

	// 0.8 Door-Navmesh: the run-time state of one navmesh triangle destination (opaque here; Game.cpp). Shared by every entry that
	// names the same navmesh, triangle and winner, and kept for the session. Its destination cell or worldspace is known from
	// the navigation data (NAVI) right away; the arrival point and the winner check need the navmesh's data, which the game has
	// only once the navmesh's cell has loaded.
	struct NavTarget;

	// 0.9 `door-facing` / `door-away` (the player only; NPCs keep heading 0): which door, and which way. Worked out at arrival
	// (ResolveDoorFacing), when the destination's cell is loaded.
	struct DoorFacingSpec
	{
		bool        away{ false };
		bool        named{ false };  // the entry names the door (else: the nearest load door to the arrival point)
		RE::FormID  door{ 0 };       // named: its runtime form ID, 0 when the plugin isn't loaded or nothing matches
		std::string text;            // named: the door as written, for the log
	};

	// What a door does instead, for one use by one actor. Holds its rule, so a pending NPC fix outlives a reload.
	struct Decision
	{
		std::shared_ptr<const Rules::Rule> rule;
		RE::TESObjectCELL*                 interior{ nullptr };  // set for an interior destination
		RE::TESWorldSpace*                 world{ nullptr };     // set for an exterior destination
		RE::NiPoint3                       position;
		RE::NiPoint3                       angle;                // radians (x tilt, y, z heading)
		std::optional<float>               compassDegrees;       // heading is a compass letter: recomputed once the cell is loaded
		std::optional<DoorFacingSpec>      doorFacing;           // 0.9 player: heading is perpendicular to a door's plane, worked out at the end of the move
		bool                               applyFacing{ false }; // player: set heading and tilt again at the end of the move (patch-file entries)
		std::shared_ptr<NavTarget>         navPending;           // 0.8 player, Door-Navmesh whose triangle isn't known yet: `position` is the navmesh's approximate location, the real point is set when the cell has loaded
	};

	// 0.9: the heading for a `door-facing` / `door-away` arrival of a_actor (the player, in the destination cell), in radians clockwise from
	// north: the door is the named one, else the nearest load door to the actor within 1024 units in the actor's cell (and, outdoors,
	// the cells around it and the world's persistent cell). Main thread. found = false: no door (why says so), heading 0. Logs what it did.
	struct DoorFacingResult
	{
		bool        found{ false };
		float       heading{ 0.0f };
		RE::FormID  door{ 0 };
		float       distance{ 0.0f };  // from the door to the actor
		std::string why;               // not found: the reason
	};
	DoorFacingResult ResolveDoorFacing(const DoorFacingSpec& a_spec, RE::TESObjectREFR* a_actor, const RE::NiPoint3& a_arrival);

	// 0.8: tries to resolve a Door-Navmesh target now (main thread): finds the navmesh in its cell if that cell is loaded, checks the
	// winner and the triangle and computes the centroid. a_cell: the cell that has just loaded, if the caller knows. Failing marks the
	// entry invalid (logged) and queues a rebuild of the rules so the door's next entry is tried.
	struct NavResolution
	{
		enum class State
		{
			kPending,   // the navmesh's cell isn't loaded (yet)
			kResolved,  // `point` is the triangle's centroid
			kFailed     // `reason` says why (winner, triangle ...)
		};
		State        state{ State::kPending };
		RE::NiPoint3 point;
		std::string  reason;
	};
	NavResolution ResolveNavigation(const std::shared_ptr<NavTarget>& a_target, RE::TESObjectCELL* a_cell = nullptr);

	// The plugin whose version of a form won (the last file of its source files), "" if none. For `dr navm-check` and `dr whereami`.
	std::string WinnerOf(const RE::TESForm* a_form);

	// nullopt = the door behaves normally. Checks the door's state each time (deleted, below minZ,
	// moved away from doorPosition) and whether the rule applies to this actor. Logs when bTrace is on.
	std::optional<Decision> Redirect(RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_actor);

	// [General] bPlannerHook (default 1) read from the INI right now: the planner hook is installed at plugin load,
	// before the rules are read.
	bool PlannerHookWanted();

	// For the NPC route planner (PathingDoor, AI/job threads), which has no actor: the destination the rule set gives the
	// door with that form ID (the PathingDoor's own copy of it), or nullopt = leave the vanilla destination. Skips rules
	// with `who: "player"`, applies "all" and "npcs", keeps the door-state checks (deleted, minZ, doorPosition). `a_handle` is
	// the PathingDoor's ref handle; the door is only looked up when the id has a rule. Reads the immutable snapshot only,
	// logs nothing. Only interior/world/position are filled in the decision.
	std::optional<Decision> RedirectForPlanner(RE::FormID a_doorId, RE::RefHandle a_handle);

	// [General] bPlannerReverse (default 1) read from the INI right now (the reverse-search handling of the planner hook).
	bool PlannerReverseWanted();

	// [General] bTrace read from the INI right now: the ghost-door hooks are only installed when it is on.
	bool TraceWantedAtLoad();

	// 0.7b: [General] bPromptHook (default 1: the door prompt and the map tooltip show the redirect's name) and bCoarseSearchHook
	// (default 1: travel-time and route estimates follow redirects), read from the INI right now (the hooks install at plugin load).
	bool PromptHookWanted();
	bool CoarseSearchHookWanted();

	// 0.7b, for the coarse door search (TeleportDoorSearch, AI/job threads): like RedirectForPlanner, but the caller already
	// holds the door reference (the search got it from the cell's door list), so there is no handle lookup. nullopt = vanilla
	// (no rule, `who` is player, destination pending, door state refuses). Reads the immutable snapshot only, logs nothing.
	std::optional<Decision> RedirectForSearch(RE::TESObjectREFR* a_door);

	// 0.7b: what the player's prompt (and the map tooltip) shows for this door, or nullopt = the game's own name (no rule, the
	// rule is for NPCs only, pending, or the door state refuses it). Quiet: runs every frame while the door is under the crosshair.
	struct PromptName
	{
		std::string text;
		bool        custom{ false };  // the rule's prompt:<text>; else the automatic name (the destination's)
	};
	std::optional<PromptName> PromptFor(RE::TESObjectREFR* a_door);

	// 0.7b: the same as a pointer to a BSFixedString that never dies (interned; see Game.cpp), or null = the game's own name.
	// The engine copies it at once. PromptEmpty is the empty name, which makes the door-name code fall through to 12975.
	const RE::BSFixedString* PromptNameFor(RE::TESObjectREFR* a_door);
	const RE::BSFixedString* PromptEmpty();

	// 0.7b: checks the engine's exterior-name function (ID 20502) before the automatic name of an exterior destination uses it.
	bool BindExteriorNameFunction();

	// Whether any rule (for anyone) names this door reference.
	bool HasRule(RE::FormID a_door);

	// The door's vanilla linked door (its teleport data's linkedDoor handle), or null. *a_handle gets that handle.
	RE::NiPointer<RE::TESObjectREFR> LinkedDoor(RE::TESObjectREFR* a_door, RE::RefHandle* a_handle = nullptr);

	// Whether the decision's destination is the cell a_cell (an interior: the same cell; an exterior: the exterior cell
	// at the rule's position, in the same worldspace).
	bool DecisionLeadsInto(const Decision& a_decision, RE::TESObjectCELL* a_cell);

	// Diagnostics: the actor's AI process level (0 high ... 3 low, -1 = no process) and a cell's cellState (7 = attached,
	// 3..6 loading, below 3 not loaded, -1 = no cell).
	int ProcessLevel(RE::TESObjectREFR* a_actor);
	int CellState(RE::TESObjectCELL* a_cell);

	// Which entry the door uses now (its file, and the line (INI) or rule number (JSON)).
	struct ActiveEntry
	{
		std::string file;
		std::size_t index{ 0 };
		bool        ini{ false };
	};
	std::optional<ActiveEntry> ActiveFor(RE::FormID a_door);

	// What the entry that a door uses says (0.6, for `dr door-info`); nullopt = the door has no entry.
	struct RuleInfo
	{
		ActiveEntry          entry;
		bool                 pending{ false };  // its exterior destination cell hasn't loaded yet: the door works normally for now
		RE::TESObjectCELL*   interior{ nullptr };
		RE::TESWorldSpace*   world{ nullptr };
		std::array<float, 3> position{};
		std::string          placement;
		std::string          who;
		std::optional<std::string> prompt;  // the entry's prompt:<text>, if any
		// 0.8 Door-Navmesh entries
		struct NavInfo
		{
			std::string                mesh;      // "0x7A2B1~Skyrim.esm" as written
			std::uint32_t              triangle{ 0 };
			std::string                winner;
			std::string                state;     // "resolved", "waiting for its cell to load" or "failed: <why>"
			std::optional<std::array<float, 3>> point;  // the centroid, once known
			std::array<float, 3>       approx{};  // the navigation data's approximate location of the navmesh
		};
		std::optional<NavInfo> nav;
	};
	std::optional<RuleInfo> RuleFor(RE::FormID a_door);

	// The exterior cell at a position (if the world has it), else the world's persistent cell.
	RE::TESObjectCELL* ExteriorCell(RE::TESWorldSpace* a_world, const RE::NiPoint3& a_position);

	// The compass north of a loaded cell, in radians (0 when unknown).
	float NorthRotation(RE::TESObjectCELL* a_cell);

	std::string Name(const RE::TESForm* a_form);

	// "0x16072~Skyrim.esm": plugin-relative form ID (uppercase hex, no padding) + the defining plugin. Empty if the form
	// has no plugin (created in game).
	std::string FormToken(const RE::TESForm* a_form);

	// The form's editor ID: its own, else from po3's Tweaks map; "" if none.
	std::string EditorId(const RE::TESForm* a_form);

	// The same token from a runtime form ID, for a form that may not be in memory (a navmesh of a cell that isn't loaded).
	// Empty if the load-order index names no plugin.
	std::string TokenOfFormId(RE::FormID a_id);
}

// Patch-file queries for the `dr` command (they read the files each time, so entries written this session count).
namespace Game
{
	// The reference a door entry names (a plugin-relative form ID, or an editor ID), as a runtime form ID; 0 if the plugin
	// isn't loaded or nothing matches.
	RE::FormID ResolveDoor(const Rules::FormRef& a_ref);

	// How many entries (plain or conditional) of one patch file resolve to this door reference.
	std::size_t EntriesInPatch(const std::string& a_patch, RE::FormID a_door);

	// Every patch file with entries for this door, in file order.
	struct FileCount
	{
		std::string patch;
		std::size_t count{ 0 };
	};
	std::vector<FileCount> FilesWithEntries(RE::FormID a_door);

	// Plain entries in ALL patch files for this door whose destination is in the same interior cell / worldspace
	// (a_space: that form's ID) within 300 units of a_position, nearest first.
	std::vector<PatchFile::Hit> NearbyDestinations(RE::FormID a_door, RE::FormID a_space, const RE::NiPoint3& a_position);
}

// 0.7: patch checks (spec: CHECKS_SPEC.md). The analysis itself is game-free (Checks.h); this builds its input from the running game.
namespace Game
{
	// Walks every form in memory for door references with teleport data and records door -> linked door -> the linked door's cell.
	// Main thread only (kDataLoaded, `dr reload`). Logs the count and the time.
	void BuildDoorMap();

	struct CheckReport
	{
		bool          found{ true };  // false: the named patch file is not known
		Checks::Result result;
		std::size_t   mapDoors{ 0 };       // load doors the door map knows
		std::size_t   mapUnresolved{ 0 };  // of those: no linked door in memory
	};

	// Checks every active entry (a_patch empty), or every entry of one patch file (name without suffix) against the current rules.
	// Builds the door map first if there is none yet. a_risks (0.10, `dr check`): also sums up each entry's door risks (Risk.h) and
	// compares them with the `; DR-RISK` comments above the entry; the load-time check leaves that out (the doors aren't loaded then).
	CheckReport CheckPatches(const std::string& a_patch, bool a_risks = false);

	// 0.10: the interior cell's label (editor ID, else token) if no load door is known to lead out of it (the door map, and the cell's own
	// references when it is loaded); nullopt = it has a way out, or that can't be told. For the "no way out" risk line of a new destination.
	std::optional<std::string> InteriorWithoutExit(RE::TESObjectCELL* a_cell);
	std::optional<std::string> InteriorWithoutExit(const Rules::FormRef& a_destination);

	// kDataLoaded and after `dr reload`: rebuilds the door map, checks every active entry and logs the summary and every line.
	CheckReport RunLoadChecks();
}

// 0.11: the plugin scanner's copy of what the game knows (SCANNER_SPEC.md): load order, the active entries and their doors and cells, the 0.7 door
// map, the 0.10 risk counts. Main thread only; the worker gets the result and never touches game data.
namespace Game
{
	std::shared_ptr<PluginScan::Context> CaptureScanContext();
}
