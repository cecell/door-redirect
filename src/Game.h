#pragma once

#include "PatchFile.h"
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

	// What a door does instead, for one use by one actor. Holds its rule, so a pending NPC fix outlives a reload.
	struct Decision
	{
		std::shared_ptr<const Rules::Rule> rule;
		RE::TESObjectCELL*                 interior{ nullptr };  // set for an interior destination
		RE::TESWorldSpace*                 world{ nullptr };     // set for an exterior destination
		RE::NiPoint3                       position;
		RE::NiPoint3                       angle;                // radians (x tilt, y, z heading)
		std::optional<float>               compassDegrees;       // heading is a compass letter: recomputed once the cell is loaded
		bool                               applyFacing{ false }; // player: set heading and tilt again at the end of the move (patch-file entries)
	};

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
