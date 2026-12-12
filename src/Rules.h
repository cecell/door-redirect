#pragma once

#include "Condition.h"

// Rule files: Data\SKSE\Plugins\DoorRedirect\*.json. Parsing only (no game), so the unit tests can run it.
// Format: see README.md. // and /* */ comments are allowed.
namespace Rules
{
	// "0x0001A2B3|Skyrim.esm" (1-8 hex digits, 0x optional; only the plugin-relative part is used),
	// or an editor ID (cells and worldspaces only). Patch files (_DOOR.ini) use "0x1234~Skyrim.esm" and "edid:Name~Plugin.esm"
	// (the editor ID then also names the plugin that defines the form).
	struct FormRef
	{
		std::uint32_t localId{ 0 };
		std::string   plugin;
		std::string   editorId;

		[[nodiscard]] bool        IsEditorId() const { return !editorId.empty(); }
		[[nodiscard]] std::string Describe() const;
	};

	// How the arrival point is used.
	enum class Placement
	{
		kNavmesh,  // the game's own: snap to the nearest navmesh (what every door does)
		kExact,    // exactly the given x,y,z
		kGround,   // x,y as given, z = the terrain height there (exteriors) plus a small lift
		kSafe      // x,y,z if the actor fits there; else the nearest clear spot; else navmesh
	};
	std::string_view Name(Placement a_placement);

	// Who the rule moves.
	enum class Who
	{
		kAll,
		kPlayer,
		kNpcs
	};
	std::string_view Name(Who a_who);

	// 0.8 `Door-Navmesh`: the destination is a navmesh triangle instead of a cell and a position. The cell or worldspace comes
	// from the navmesh (the navigation data's record of it), the arrival point is the triangle's centroid, and `winner` names
	// the plugin whose version of the navmesh the triangle number belongs to (another mod's override can renumber triangles).
	struct NavmeshTarget
	{
		FormRef       mesh;
		std::uint32_t triangle{ 0 };
		std::string   winner;  // plugin file name, as written
	};

	// 0.9 `door-facing` / `door-away` as the angle of a patch-file entry: at arrival the player faces exactly perpendicular to a door's
	// plane (src/Facing.h). `door` names the door; none = the nearest load door to the arrival point.
	struct DoorFacing
	{
		bool                   away{ false };  // door-away: facing away from the door, as if just walked out of it; else door-facing: towards it
		std::optional<FormRef> door;
	};

	struct Rule
	{
		std::string file;    // the rule file's name, for messages
		std::size_t index{ 0 };  // JSON: position in its "rules" array, from 1. INI: the entry's line number
		bool        ini{ false };  // from a _DOOR.ini patch file (see PatchFile.h)
		std::string name;    // optional label

		FormRef                            door;
		std::string                        whenText;
		Condition::Expression              when;
		std::optional<std::array<float, 3>> doorPosition;  // expected position of the door reference
		float                              tolerance{ 2.0f };     // +/- units per axis around doorPosition
		float                              minZ{ -30000.0f };     // a door below this (dropped/disabled) is ignored

		// Destination: an interior cell, or a worldspace (exterior; the position picks the cell).
		std::optional<FormRef>  cell;
		std::optional<FormRef>  world;
		std::optional<NavmeshTarget> navmesh;  // 0.8 INI Door-Navmesh: set instead of cell/world/position (position is filled in at run time)
		std::array<float, 3>    position{};
		std::optional<float>    angleDegrees;  // facing, degrees clockwise from north (+Y); default 0
		std::optional<DoorFacing> doorFacing;  // 0.9 INI angle door-facing / door-away[:<door>]: the heading is worked out at arrival (angleDegrees and compassDegrees are then unused)
		std::optional<float>    compassDegrees;  // INI compass letter: heading on the player's compass; world heading = this + the cell's north rotation
		float                   tiltDegrees{ 0.0f };  // INI: view tilt as `player.getangle x` prints it (negative = up)
		bool                    cellMayBeExterior{ false };  // INI: "cell" may name an interior cell, an exterior cell (-> its worldspace) or a worldspace itself
		Placement              placement{ Placement::kNavmesh };
		Who                     who{ Who::kAll };
		std::optional<std::string> prompt;  // INI `prompt:<text>` (0.7b): the text the player's door prompt and the map tooltip show instead of the destination's name

		[[nodiscard]] std::string Label() const;  // "file.json rule 3 (name)"
	};

	struct ParseResult
	{
		std::vector<Rule>        rules;
		std::vector<std::string> errors;  // each names the file and rule; the rule is skipped
	};

	ParseResult ParseFile(std::string_view a_json, std::string_view a_fileName);

	// Exposed for the tests.
	std::optional<FormRef> ParseFormRef(std::string_view a_text, bool a_allowEditorId);
}
