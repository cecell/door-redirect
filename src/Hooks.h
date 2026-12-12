#pragma once

// Where DoorRedirect changes a load door's destination (traced in 1.7.104; docs/research/door-teleport-1.7.104.md):
//   player: the call that queues the player's move (DoPlayerTeleport 17924 -> 40442), plus the arrival function;
//   NPCs:   the destination reads inside TESObjectDOOR::Activate's immediate teleport (17922);
//   both:   the navmesh snap (37438) on arrival, which the rule's placement can replace;
//   route planning (0.3): PathingDoor vtable slot 0xB (30821), the far-side location the NPC planner expands a door to;
//   0.7b: the destination name of the door prompt / map tooltip (call sites of 20216, 11731, 12975 in 17923, 17933, 53072, 53086)
//         and the coarse door search (call sites of 20216, 12976, 12974, 12972 in 30933, 30658, 30659).
// Every patch site is checked first (a call to the expected function); if any check fails, that path stays vanilla.
namespace Hooks
{
	void Install();

	// 0.7b: whether the door-prompt hook (bPromptHook) and the coarse-search hook (bCoarseSearchHook) are in (at least partly) for `dr door-info`.
	bool PromptHookInstalled();
	bool CoarseSearchHookInstalled();

	// 0.6 (`dr door-info`): the planner's own view of a place. Builds a BSPathingLocation for a point in a cell (an interior cell,
	// or a worldspace for an exterior) with the engine's location builder (30640) and asks the planner's usability test (90366,
	// which finds the navmesh and triangle), exactly as the NPC route planner does for a door's far side. Works for cells that
	// aren't loaded. Main thread; the planner itself runs this on job threads.
	struct LocationInfo
	{
		bool           available{ false };  // the engine functions were verified and the point could be tried
		bool           usable{ false };     // the planner would accept it (a navmesh was found there)
		RE::FormID     navmesh{ 0 };        // when usable: the navmesh info's ID (a navmesh form ID)
		std::uint16_t  triangle{ 0xFFFF };  // when usable: the triangle in it (0xFFFF = none found)
	};
	LocationInfo ResolveLocation(const RE::NiPoint3& a_position, RE::TESObjectCELL* a_interior, RE::TESWorldSpace* a_world);
}
