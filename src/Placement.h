#pragma once

#include "Game.h"

// The arrival point: what replaces the game's navmesh snap (37438) for a redirected door.
namespace Placement
{
	// The game's snap: moves *a_io to a nearby navmesh point (unchanged when there is no navmesh).
	using SnapFn = void(RE::TESObjectREFR* a_actor, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world, float a_rotZ, RE::NiPoint3* a_io);

	// At kDataLoaded: listens for the end of the player's moves ("safe" and indoor "ground" finish there).
	void Install();

	// On a new game or before a save loads: drops waiting fixes (they belong to the old session).
	void Reset();

	// The player is arriving through a redirected door: once the move has finished, set heading and tilt again
	// (a compass letter needs the loaded cell's north rotation). Only entries with Decision::applyFacing.
	void NoteArrival(const Game::Decision& a_decision);

	// ---- probes for the console commands (main thread; the actor's cell must be loaded)

	// The z of the first collision surface straight below a_from (up to a_maxDrop units), or nullopt (none, or no
	// collision loaded).
	std::optional<float> FloorBelow(RE::Actor* a_actor, const RE::NiPoint3& a_from, float a_maxDrop);

	struct NavmeshProbe
	{
		bool  any{ false };       // the cell (and its neighbours outdoors) has navmesh triangles at all
		bool  on{ false };        // the point is on a triangle (within 64 units in z)
		float distance{ 0.0f };   // to the nearest triangle (valid when any)
	};
	NavmeshProbe ProbeNavmesh(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point);

	// ---- 0.6: probes for `dr whereami`, `dr door-info` and `dr tp-door-dest` (main thread; loaded data only)

	// The loaded navmesh triangle under a point (x,y inside it, its surface within 64 units of the point's z): which navmesh
	// (form ID), which triangle (index in that navmesh) and how many triangles it has.
	struct NavmeshHit
	{
		bool          any{ false };  // the cell (and its neighbours outdoors) has navmesh triangles at all
		bool          on{ false };
		RE::FormID    mesh{ 0 };
		std::uint32_t triangle{ 0 };
		std::uint32_t triangleCount{ 0 };
	};
	NavmeshHit FindNavmeshTriangle(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point);

	// Whether a_actor can stand at the x,y of a_target: the floor under it (a ray down from a_target.z + 128), room for a body
	// there, and a navmesh triangle at the floor. The actor's cell must be loaded.
	struct SpotCheck
	{
		bool                 safe{ false };
		std::string          reason;  // why not, when !safe
		std::optional<float> floorZ;
		RE::NiPoint3         feet;    // where the actor should stand: the floor plus a small lift (a_target when there is no floor)
		NavmeshHit           navmesh; // at the floor
	};
	SpotCheck CheckSpot(RE::Actor* a_actor, RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_target);

	// The navmesh door portal (doorPortals, else closedDoors) that belongs to a door, searched in the navmeshes of the cell
	// the door is in (and, outdoors, its neighbours).
	struct PortalInfo
	{
		enum class Kind
		{
			kCellNotLoaded,  // no navmesh data in memory for the door's cell
			kNone,           // none of the loaded navmeshes has a portal for it
			kFound           // `mesh`/`triangle`: the portal for this door, or (sameDoor false) the nearest portal of another door
		};
		Kind          kind{ Kind::kCellNotLoaded };
		std::size_t   meshes{ 0 };  // navmeshes searched
		RE::FormID    mesh{ 0 };
		std::uint32_t triangle{ 0 };
		std::uint32_t triangleCount{ 0 };
		bool          triangleExists{ false };  // triangle < triangleCount
		bool          sameDoor{ false };        // the portal's PathingDoor is this door
		RE::FormID    portalDoor{ 0 };          // the portal's own door reference (form ID), when not this door
		bool          closedList{ false };      // found in closedDoors rather than doorPortals
		bool          unknownType{ false };     // the portal's door isn't a PathingDoor (not examined)
		float         distance{ 0.0f };         // sameDoor false: from the door to that triangle's centre
	};
	PortalInfo FindDoorPortal(RE::TESObjectCELL* a_cell, RE::TESObjectREFR* a_door);

	// bTrace only (the caller checks): after an NPC used a redirected door, logs where it is 1 s and 3 s later (its cell,
	// position, whether its 3D is loaded, whether it is disabled) next to where the rule sent it.
	void TraceNpcArrival(RE::TESObjectREFR* a_actor, RE::TESObjectREFR* a_door, const Game::Decision& a_decision);

	// Called where the game would snap. *a_io holds the rule's position on entry; leaves the final point there.
	void Apply(const Game::Decision& a_decision, RE::TESObjectREFR* a_actor, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world,
		float a_rotZ, RE::NiPoint3* a_io, SnapFn* a_vanilla);
}
