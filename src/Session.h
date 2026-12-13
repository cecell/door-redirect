#pragma once

#include "Game.h"

// The registration state of the `dr` console command: a patch file, a door, a destination, and the armed door capture
// (add-door, or conflicts).
// In memory only (an unfinished patch is lost when the game ends); it survives loading a save within a session.
namespace Session
{
	// Where the player stood when `dr add-door` ran ("the door position" for `dr tp-to-door`).
	struct Spot
	{
		RE::FormID   cell{ 0 };
		RE::FormID   world{ 0 };  // 0 for an interior
		RE::NiPoint3 position;
		float        angleX{ 0.0f };  // radians, as the game keeps them
		float        angleZ{ 0.0f };
	};

	struct DoorReg
	{
		RE::FormID  ref{ 0 };
		std::string token;  // "0x16072~Skyrim.esm"
	};

	struct DestReg
	{
		RE::FormID  cell{ 0 };
		RE::FormID  world{ 0 };  // 0 for an interior
		double      x{ 0 }, y{ 0 }, z{ 0 };
		double      angleDegrees{ 0 };  // heading as `player.getangle z` prints it (0 to 360)
		double      tiltDegrees{ 0 };   // as `player.getangle x` prints it
		double      rollDegrees{ 0 };   // `player.getangle y` (0 for actors); shown only
		std::string facingText;         // 0.9 `dr set-facing`: a compass letter, door-away or door-facing[:<door>], written as the entry's angle instead of angleDegrees; "" = angleDegrees
		std::string placement;          // navmesh, or exact when forced
		std::string cellToken, cellEdid, worldToken, worldEdid;  // `dr write-patch` writes worldToken for an exterior (world != 0), else cellToken
	};

	// What the next `dr` command's "run again" refers to. Any other command resets it.
	enum class Capture
	{
		kNone,
		kAdd,    // dr add-door: register the door
		kCheck,  // dr conflicts: only report the patch files that have entries for it
		kInfo    // dr door-info: print what is known about it
	};

	enum class Confirm
	{
		kNone,
		kDeregDoor,
		kDeregDest,
		kAddDoor,  // add-door while a door is registered: run again to replace it
		kCancel,
		kTooHigh  // set-destination: "too high", run again for the recommended z
	};

	struct TooHigh
	{
		RE::FormID   cell{ 0 };
		RE::NiPoint3 position;
	};

	// The last load door the player went through this session (0.6, for `dr tp-door-dest`).
	struct LastDoor
	{
		RE::FormID  ref{ 0 };
		std::string token;
	};

	// `dr tp-door-dest` waiting for the move to the arrival point to finish: then the z is fixed to the floor and the spot checked.
	struct TpDoor
	{
		RE::FormID   door{ 0 };
		std::string  token;
		bool         force{ false };
		RE::FormID   cell{ 0 };  // the cell the move goes to (an exterior cell: the one at the target)
		RE::NiPoint3 target;
		Spot         back;       // where the player was
	};

	struct State
	{
		std::string             patch;  // name without _DOOR.ini; empty = none chosen
		std::optional<DoorReg>  door;
		std::optional<DestReg>  dest;
		Rules::Who              who{ Rules::Who::kAll };  // 0.7 `dr set-who`: who the entry being built applies to (written by write-patch, then back to all)
		std::optional<std::string> prompt;               // 0.7b `dr set-prompt`: the prompt text of the entry being built (none = automatic); written by write-patch, then reset
		std::optional<Spot>     doorSpot;
		Capture                 capture{ Capture::kNone };  // armed: the next load door the player uses is taken (see CaptureDoor)
		bool                    patchFileExisted{ false };  // the chosen file existed when chosen (or after a write)
		Confirm                 confirm{ Confirm::kNone };
		std::optional<TooHigh>  tooHigh;
		std::vector<std::string> listed;  // the last `dr list-patches`, all pages, for `dr patch --n--`
		int                     listPage{ 0 };
		std::vector<std::string> pluginsListed;  // 0.11 the last `dr list-plugins` (filtered, all pages), for `dr scan-plugin --n--`
		int                     pluginsPage{ 0 };
		std::string             pluginsFilter;
		std::string             entriesFile;  // the patch the last `dr list-entries` listed (the default file of `dr toggle --5--`)
		int                     entriesPage{ 0 };
		std::optional<LastDoor> lastDoor;
		std::optional<TpDoor>   tpDoor;
		// After an armed capture: shown when the player's move has finished.
		std::optional<std::string> arrivalText;    // console (may be several lines)
		std::optional<std::string> arrivalNotice;  // notification
		std::optional<RE::FormID>  arrivalInfoDoor;  // after a door-info capture: the door whose info is printed when the move has finished
	};

	State& Get();

	// "0x16072~Skyrim.esm" -> "Skyrim.esm" / "0x16072"
	std::string PluginOf(const std::string& a_token);
	std::string IdOf(const std::string& a_token);

	// The text for a registered door (DOOR-SUCCESS), plus a "(Replaces ...)" line if one was replaced.
	std::string DoorSuccessText(const std::string& a_token);

	// Called from the player's door hook for every load door the player goes through. When armed: registers the door
	// and returns the move to the saved position (placement exact), so the door isn't used. Otherwise nullopt.
	std::optional<Game::Decision> CaptureDoor(RE::TESObjectREFR* a_door);

	// End of every player move (PositionPlayerEvent kFinish): shows the capture's result, finishes a waiting `dr tp-door-dest`.
	void OnPlayerMoveFinished();

	// The player has just used this load door (the hook that queues the player's move).
	void NoteDoorUse(RE::TESObjectREFR* a_door);

	// A move was just started with MoveTo, which may or may not send PositionPlayerEvent kFinish: if none comes, the move is
	// treated as finished once the loading screen is gone and the player's 3D is loaded (so a waiting result is shown anyway).
	void ExpectMoveFinish();

	// A notification a moment after any loading screen has closed (the same pattern as after a capture).
	void Notice(std::string a_text);

	// Before a save loads or a new game starts: an arrival message waiting for a move that was lost.
	void OnLoad();

	// Registers a_door (replacing any) and disarms.
	void RegisterDoor(RE::TESObjectREFR* a_door, const std::string& a_token);

	// Lines to show after a door is registered or a destination set: "already N entries" in the open patch (door only),
	// and entries in any patch file with a destination within 300 units (door and destination). "" if none.
	std::string EntriesText(RE::FormID a_door);
	std::string NearbyText();

	// `dr conflicts` output.
	std::string ConflictText(const std::string& a_token, const std::vector<Game::FileCount>& a_files);

	// After a save has loaded (kPostLoadGame): an open patch is reported once the game is running again, and the startup check
	// notice (SetStartupNotice) is shown once.
	void OnPostLoad();

	// The patch-check notification found at kDataLoaded: shown (once) after the first save loads.
	void SetStartupNotice(std::string a_text);
	// At kDataLoaded: listens for the loading menu closing.
	void Install();
}
