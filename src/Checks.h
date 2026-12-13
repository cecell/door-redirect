#pragma once

#include "Rules.h"

#include <set>
#include <unordered_map>

// 0.7 patch checks (`dr check`, and at load): what the entries do to the doors of the load order. The analysis is game-free: Game.cpp
// builds the door map and the entry list from the running game and hands them over, so the unit tests can run the rules. Spec:
// CHECKS_SPEC.md.
namespace Checks
{
	// One load door the game knows about (an in-memory reference whose base is a DOOR and that has teleport data), by form ID only;
	// names are looked up through Input when a message is written.
	struct DoorRec
	{
		std::uint32_t id{ 0 };
		std::uint32_t cell{ 0 };  // the cell the door stands in (0 = unknown)
		bool          cellInterior{ false };
		std::uint32_t linked{ 0 };  // the vanilla linked door (0 = its link couldn't be resolved)
		std::uint32_t dest{ 0 };    // the cell the linked door stands in = where the door leads (0 = unknown)
		bool          destInterior{ false };
		bool          mutual{ false };  // the linked door's own link is this door
	};

	struct DoorMap
	{
		std::unordered_map<std::uint32_t, DoorRec>                       doors;
		std::size_t                                                      considered{ 0 };  // load doors found
		std::size_t                                                      unresolved{ 0 };  // of those: the linked door isn't in memory, so no destination
		double                                                           milliseconds{ 0 };
		// Built by Index():
		std::unordered_map<std::uint32_t, std::vector<std::uint32_t>>    intoCell;  // interior cell -> the doors whose vanilla destination it is
		std::unordered_map<std::uint32_t, std::size_t>                   inCell;    // cell -> how many known load doors stand in it

		void Index();
	};

	// An active entry's effect on one door.
	struct Redirect
	{
		std::uint32_t door{ 0 };
		Rules::Who    who{ Rules::Who::kAll };
		std::uint32_t destInterior{ 0 };  // the interior cell it leads to; 0 for an exterior or a destination still pending
	};

	enum class State
	{
		kActive,
		kPending,   // active, but the exterior destination cell hasn't loaded yet
		kInvalid,   // not used: plugin missing, door missing ...
		kShadowed   // another entry won the door (only checked when a whole file is checked)
	};

	// A cell or worldspace's position in the exterior grid.
	struct Grid
	{
		int x{ 0 }, y{ 0 };
		bool operator==(const Grid&) const = default;
	};

	// 0.10: what the risk rules say about an entry's door (RISK_SPEC.md); set by Game.cpp for `dr check`.
	struct RiskSummary
	{
		std::size_t high{ 0 };
		std::size_t medium{ 0 };
		std::size_t low{ 0 };
		bool        fromComments{ false };  // the door isn't in memory: counted from the entry's `; DR-RISK` comments instead
		bool        outOfDate{ false };     // the comments in the file differ from what the rules find now
	};

	struct Entry
	{
		std::string   file;
		bool          ini{ true };
		std::size_t   line{ 0 };       // INI line, or JSON rule number
		std::string   doorToken;       // "0x16072~Skyrim.esm" (or what the entry wrote)
		std::uint32_t doorId{ 0 };     // 0 = unknown
		State         state{ State::kActive };
		std::string   reason;          // kInvalid: why; kPending: nothing
		Rules::Who    who{ Rules::Who::kAll };

		std::uint32_t destInterior{ 0 };  // interior cell the entry leads into (0 = exterior or unknown)
		std::string   destName;           // that cell or the worldspace, for messages
		std::string   destCellToken;      // the destination as written, for a pending entry
		std::string   navPending;         // 0.8 a pending Door-Navmesh entry: "navmesh 0x.. triangle N (winner X)" (set instead of destCellToken)
		// (b) the doors known to stand in the destination interior: nullopt = can't tell (the cell isn't loaded and nothing known stands in it)
		std::optional<std::size_t> destDoors;
		// (d) an entry that names an exterior cell: that cell's grid (nullopt = the cell isn't known) and the one the position falls in
		bool                       namesCell{ false };
		std::string                cellName;
		std::optional<Grid>        cellGrid;
		std::optional<Grid>        positionGrid;
		// 0.9 an entry whose angle is door-facing / door-away: the word as written ("" = the angle is something else), the door it names
		// (empty = the nearest one at arrival) and whether that door is known in memory
		std::string                facingWord;
		std::string                facingDoor;
		bool                       facingDoorKnown{ true };
		// 0.10 the door's risks (nullopt = not evaluated)
		std::optional<RiskSummary> risk;
	};

	struct Input
	{
		const DoorMap*                                       map{ nullptr };
		std::unordered_map<std::uint32_t, Redirect>          redirects;  // every active entry, by door
		std::vector<Entry>                                   entries;    // what to check, in order
		std::function<std::string(std::uint32_t)>            cellName;   // interior cell form ID -> editor ID, else token
		std::function<std::string(std::uint32_t)>            doorName;   // door form ID -> token
	};

	enum class Kind
	{
		kProblem,
		kNote
	};

	struct Line
	{
		Kind        kind{ Kind::kNote };
		std::string text;  // starts with "DR: "
	};

	struct Result
	{
		std::size_t       entries{ 0 };
		std::size_t       problems{ 0 };
		std::size_t       notes{ 0 };
		std::vector<Line> lines;  // problems and notes of every entry, in entry order
		std::string       Summary() const;  // "DR: Checked 12 entries: 2 problem(s), 1 note(s)."
	};

	// How many ways lead into an interior cell for the player (a_player) or for NPCs: every known load door whose effective destination is
	// that cell (its vanilla link into it and not redirected elsewhere for that audience, or redirected into it).
	std::size_t WaysInto(const Input& a_input, std::uint32_t a_cell, bool a_player);

	Result Run(const Input& a_input);

	// "DR: DoorRedirect found 3 problem(s) in patch files. Run 'dr check' in the console."
	std::string NoticeText(std::size_t a_problems);

	// "<file> line <n>" for an INI entry, "<file> rule <n>" for a JSON one.
	std::string Where(const Entry& a_entry);
}
