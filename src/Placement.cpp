#include "Placement.h"

#include "Session.h"

#include <thread>

namespace Placement
{
	namespace
	{
		constexpr float kLift = 4.0f;          // above the ground found ("ground"/"safe"), so the actor drops onto it
		constexpr float kBodyHeight = 128.0f;  // room needed above the feet
		constexpr float kRadius = 32.0f;       // room needed around the body (a humanoid's capsule is ~20-30)
		constexpr float kFloorAbove = 64.0f;   // look for a floor from this far above the given z ...
		constexpr float kFloorBelow = 512.0f;  // ... down to this far below it
		constexpr std::array kSearchRadii{ 32.0f, 64.0f, 96.0f, 128.0f, 192.0f, 256.0f, 384.0f, 512.0f };
		constexpr float       kNavmeshDeltaZ = 64.0f;     // a floor this close (in z) to a navmesh triangle above/below it is on the navmesh
		constexpr float       kNavmeshSearch = 2048.0f;   // navmesh triangles this close (x,y) to the target are candidates too ...
		constexpr float       kNavmeshSearchZ = 512.0f;   // ... if their centre is within this of the target's z
		constexpr std::size_t kNavmeshCandidates = 48;    // ... the nearest this many
		constexpr float       kMovedTolerance = 128.0f;   // an NPC this far from where it was put has moved on: leave it alone

		// TESObjectCELL land height (AE 18998, verified in 1.6.1170 and 1.7.104): terrain height at x,y if the cell's LAND
		// data is loaded; false for interiors, unloaded land or x,y outside the cell.
		std::optional<float> LandHeight(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_pos)
		{
			if (!a_cell || a_cell->IsInteriorCell()) {
				return std::nullopt;
			}
			using Fn = bool(RE::TESObjectCELL*, const RE::NiPoint3*, float*);
			static REL::Relocation<Fn> fn{ REL::ID(18998) };
			float height = 0.0f;
			return fn(a_cell, &a_pos, &height) ? std::optional<float>(height) : std::nullopt;
		}

		struct Physics
		{
			RE::bhkWorld* world{ nullptr };
			RE::CFilter   filter;
		};

		// Collision of the actor's cell, with a ray filter that collides like the actor (so the actor itself is skipped).
		std::optional<Physics> PhysicsFor(RE::TESObjectREFR* a_actor, RE::TESObjectCELL* a_cell)
		{
			auto* actor = a_actor ? a_actor->As<RE::Actor>() : nullptr;
			auto* world = a_cell ? a_cell->GetbhkWorld() : nullptr;
			if (!actor || !world || !a_cell->IsAttached()) {
				return std::nullopt;
			}
			Physics physics;
			physics.world = world;
			actor->GetCollisionFilterInfo(physics.filter);
			return physics;
		}

		// The first thing a ray meets that the actor would collide with: the hit point.
		std::optional<RE::NiPoint3> Ray(const Physics& a_physics, const RE::NiPoint3& a_from, const RE::NiPoint3& a_to)
		{
			const float     scale = RE::bhkWorld::GetWorldScale();
			RE::bhkPickData pick;
			pick.rayInput.from = RE::hkVector4(a_from * scale);
			pick.rayInput.to = RE::hkVector4(a_to * scale);
			pick.rayInput.filterInfo = a_physics.filter;
			{
				const RE::BSReadLockGuard lock{ a_physics.world->worldLock };
				a_physics.world->PickObject(pick);
			}
			if (!pick.rayOutput.HasHit()) {
				return std::nullopt;
			}
			return a_from + (a_to - a_from) * pick.rayOutput.hitFraction;
		}

		// The floor under x,y near a_z: the first surface a ray from a little above meets.
		std::optional<RE::NiPoint3> Floor(const Physics& a_physics, float a_x, float a_y, float a_z)
		{
			return Ray(a_physics, { a_x, a_y, a_z + kFloorAbove }, { a_x, a_y, a_z - kFloorBelow });
		}

		// Whether an actor standing at a_feet has room: not under the terrain, nothing in the body column,
		// nothing within kRadius around it at waist and head height.
		bool Fits(const Physics& a_physics, RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_feet, std::string* a_why)
		{
			if (const auto land = LandHeight(a_cell, a_feet); land && *land > a_feet.z + 8.0f) {
				if (a_why) {
					*a_why = std::format("under the terrain (land at {:.0f})", *land);
				}
				return false;
			}
			const RE::NiPoint3 low{ a_feet.x, a_feet.y, a_feet.z + 16.0f };
			const RE::NiPoint3 high{ a_feet.x, a_feet.y, a_feet.z + kBodyHeight };
			if (Ray(a_physics, low, high) || Ray(a_physics, high, low)) {
				if (a_why) {
					*a_why = "something in the body's space";
				}
				return false;
			}
			constexpr float kDiagonal = 0.7071f;
			constexpr std::array<std::pair<float, float>, 8> kDirections{ { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f },
				{ kDiagonal, kDiagonal }, { kDiagonal, -kDiagonal }, { -kDiagonal, kDiagonal }, { -kDiagonal, -kDiagonal } } };
			for (const float height : { 48.0f, 112.0f }) {
				const RE::NiPoint3 from{ a_feet.x, a_feet.y, a_feet.z + height };
				for (const auto& [dx, dy] : kDirections) {
					if (Ray(a_physics, from, from + RE::NiPoint3{ dx * kRadius, dy * kRadius, 0.0f })) {
						if (a_why) {
							*a_why = std::format("blocked within {:.0f} units at height {:.0f}", kRadius, height);
						}
						return false;
					}
				}
			}
			return true;
		}

		// ---- navmesh: where actors can walk. A building's closed shell, a rock's inside or a sealed-off
		// pocket has none, however much room the collision leaves there, so "safe" only takes spots on it.

		struct NavTriangle
		{
			RE::NiPoint3  a, b, c;
			RE::FormID    mesh{ 0 };   // the navmesh's form ID (0.6: for `dr whereami` and `dr door-info`)
			std::uint32_t index{ 0 };  // the triangle's index in that navmesh
			std::uint32_t count{ 0 };  // how many triangles that navmesh has
		};

		// The interior itself, or the attached exterior cells at and around the point (its 3x3 block).
		std::vector<RE::TESObjectCELL*> CellsAround(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point)
		{
			std::vector<RE::TESObjectCELL*> cells;
			if (!a_cell) {
				return cells;
			}
			auto* world = a_cell->IsInteriorCell() ? nullptr : a_cell->GetRuntimeData().worldSpace;
			if (!world) {
				cells.push_back(a_cell);
				return cells;
			}
			for (int dx = -1; dx <= 1; ++dx) {
				for (int dy = -1; dy <= 1; ++dy) {
					auto* cell = Game::ExteriorCell(world, { a_point.x + dx * 4096.0f, a_point.y + dy * 4096.0f, a_point.z });
					if (cell && cell != world->persistentCell && cell->IsAttached() && std::ranges::find(cells, cell) == cells.end()) {
						cells.push_back(cell);
					}
				}
			}
			return cells;
		}

		// Every live navmesh triangle of the cells (main thread: the cells are attached and not changing).
		std::vector<NavTriangle> NavmeshOf(const std::vector<RE::TESObjectCELL*>& a_cells)
		{
			std::vector<NavTriangle> triangles;
			for (auto* cell : a_cells) {
				const auto* meshes = cell->GetRuntimeData().navMeshes;
				if (!meshes) {
					continue;
				}
				for (const auto& mesh : meshes->navMeshes) {
					if (!mesh) {
						continue;
					}
					const auto&   vertices = mesh->vertices;
					const auto    count = static_cast<std::uint32_t>(mesh->triangles.size());
					std::uint32_t index = 0;
					for (const auto& triangle : mesh->triangles) {
						const auto here = index++;
						if (triangle.triangleFlags.any(RE::BSNavmeshTriangle::TriangleFlag::kDeleted) ||
							triangle.vertices[0] >= vertices.size() || triangle.vertices[1] >= vertices.size() || triangle.vertices[2] >= vertices.size()) {
							continue;
						}
						triangles.push_back({ vertices[triangle.vertices[0]].location, vertices[triangle.vertices[1]].location, vertices[triangle.vertices[2]].location,
							mesh->GetFormID(), here, count });
					}
				}
			}
			return triangles;
		}

		// The triangle that covers x,y with its surface within kNavmeshDeltaZ of the point (the one closest in z), or null.
		const NavTriangle* TriangleOn(const std::vector<NavTriangle>& a_triangles, const RE::NiPoint3& a_point)
		{
			const NavTriangle* best = nullptr;
			float              bestDz = std::numeric_limits<float>::max();
			for (const auto& triangle : a_triangles) {
				const auto& a = triangle.a;
				const auto& b = triangle.b;
				const auto& c = triangle.c;
				const float d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
				if (std::abs(d) < 1e-6f) {
					continue;
				}
				const float l1 = ((b.y - c.y) * (a_point.x - c.x) + (c.x - b.x) * (a_point.y - c.y)) / d;
				const float l2 = ((c.y - a.y) * (a_point.x - c.x) + (a.x - c.x) * (a_point.y - c.y)) / d;
				const float l3 = 1.0f - l1 - l2;
				constexpr float kEdge = -0.001f;
				if (l1 < kEdge || l2 < kEdge || l3 < kEdge) {
					continue;
				}
				const float dz = std::abs(l1 * a.z + l2 * b.z + l3 * c.z - a_point.z);
				if (dz <= kNavmeshDeltaZ && dz < bestDz) {
					best = &triangle;
					bestDz = dz;
				}
			}
			return best;
		}

		// Whether a triangle covers x,y with its surface within kNavmeshDeltaZ of the point.
		bool OnNavmesh(const std::vector<NavTriangle>& a_triangles, const RE::NiPoint3& a_point)
		{
			return TriangleOn(a_triangles, a_point) != nullptr;
		}

		// The closest point of triangle abc to p (Ericson, Real-Time Collision Detection 5.1.5).
		RE::NiPoint3 ClosestOnTriangle(const RE::NiPoint3& p, const RE::NiPoint3& a, const RE::NiPoint3& b, const RE::NiPoint3& c)
		{
			const auto ab = b - a, ac = c - a, ap = p - a;
			const float d1 = ab.Dot(ap), d2 = ac.Dot(ap);
			if (d1 <= 0.0f && d2 <= 0.0f) {
				return a;
			}
			const auto bp = p - b;
			const float d3 = ab.Dot(bp), d4 = ac.Dot(bp);
			if (d3 >= 0.0f && d4 <= d3) {
				return b;
			}
			if (const float vc = d1 * d4 - d3 * d2; vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
				return a + ab * (d1 / (d1 - d3));
			}
			const auto cp = p - c;
			const float d5 = ab.Dot(cp), d6 = ac.Dot(cp);
			if (d6 >= 0.0f && d5 <= d6) {
				return c;
			}
			if (const float vb = d5 * d2 - d1 * d6; vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
				return a + ac * (d2 / (d2 - d6));
			}
			if (const float va = d3 * d6 - d5 * d4; va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
				return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
			}
			const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
			const float denom = 1.0f / (va + vb + vc);
			return a + ab * (vb * denom) + ac * (vc * denom);
		}

		// "safe": the nearest spot to the target where the actor fits and that is on the navmesh. Tries the
		// target, rings around it, then the centres of the nearest navmesh triangles. Without any navmesh
		// loaded (some modded cells) collision alone decides. nullopt if nothing works.
		std::optional<RE::NiPoint3> FindClear(const Physics& a_physics, RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_target, std::string& a_log)
		{
			const auto navmesh = NavmeshOf(CellsAround(a_cell, a_target));
			struct Candidate
			{
				RE::NiPoint3 point;
				float        distance;
			};
			std::vector<Candidate> candidates{ { a_target, 0.0f } };
			constexpr float kDiagonal = 0.7071f;
			constexpr std::array<std::pair<float, float>, 8> kDirections{ { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { -1.0f, 0.0f }, { 0.0f, -1.0f },
				{ kDiagonal, kDiagonal }, { -kDiagonal, kDiagonal }, { -kDiagonal, -kDiagonal }, { kDiagonal, -kDiagonal } } };
			for (const float radius : kSearchRadii) {
				for (const auto& [dx, dy] : kDirections) {
					candidates.push_back({ { a_target.x + dx * radius, a_target.y + dy * radius, a_target.z }, radius });
				}
			}
			{
				std::vector<Candidate> centres;
				for (const auto& [a, b, c, mesh, index, count] : navmesh) {
					const RE::NiPoint3 centre = (a + b + c) / 3.0f;
					const float        distance = std::hypot(centre.x - a_target.x, centre.y - a_target.y);
					if (distance <= kNavmeshSearch && std::abs(centre.z - a_target.z) <= kNavmeshSearchZ) {
						centres.push_back({ centre, distance });
					}
				}
				const auto keep = std::min(centres.size(), kNavmeshCandidates);
				std::ranges::partial_sort(centres, centres.begin() + static_cast<std::ptrdiff_t>(keep), {}, &Candidate::distance);
				candidates.insert(candidates.end(), centres.begin(), centres.begin() + static_cast<std::ptrdiff_t>(keep));
			}
			std::ranges::stable_sort(candidates, {}, &Candidate::distance);
			if (navmesh.empty()) {
				a_log += "; no navmesh loaded here, collision only";
			}

			for (std::size_t i = 0; i < candidates.size(); ++i) {
				const auto& c = candidates[i].point;
				const auto  floor = Floor(a_physics, c.x, c.y, c.z);
				std::string why;
				if (!floor) {
					why = "no floor";
				} else if (!navmesh.empty() && !OnNavmesh(navmesh, *floor)) {
					why = "not on the navmesh (inside or under something)";
				} else {
					const RE::NiPoint3 feet{ floor->x, floor->y, floor->z + kLift };
					if (Fits(a_physics, a_cell, feet, &why)) {
						if (i > 0) {
							a_log += std::format("; moved {:.0f} units to a clear spot", std::hypot(feet.x - a_target.x, feet.y - a_target.y));
						}
						return feet;
					}
				}
				if (i == 0) {
					a_log += std::format("; target unusable ({})", why);
				}
			}
			a_log += std::format("; none of {} spots nearby is clear", candidates.size());
			return std::nullopt;
		}

		// "safe" (and "ground" without terrain data) for an actor that has arrived: the spot, then moves it
		// there. Returns false, doing nothing, when the actor's collision isn't loaded and a_mustFinish is false.
		bool Settle(RE::Actor* a_actor, const Game::Decision& a_decision, bool a_mustFinish)
		{
			auto*       cell = a_actor->GetParentCell();
			const auto& rule = *a_decision.rule;
			const auto  physics = a_actor->Is3DLoaded() ? PhysicsFor(a_actor, cell) : std::nullopt;
			if (!physics && !a_mustFinish) {
				return false;
			}
			std::string log = std::format("{} {}: {} placement after arrival", Game::Name(a_actor), rule.Label(), Rules::Name(rule.placement));
			std::optional<RE::NiPoint3> spot;
			if (!physics) {
				log += "; no collision loaded";
			} else if (rule.placement == Rules::Placement::kGround) {
				if (const auto floor = Floor(*physics, a_decision.position.x, a_decision.position.y, a_decision.position.z)) {
					spot = RE::NiPoint3{ floor->x, floor->y, floor->z + kLift };
				} else {
					log += "; no floor under the target";
				}
			} else {
				spot = FindClear(*physics, cell, a_decision.position, log);
			}
			if (!spot) {
				// Fall back to the game's own choice for this point: the navmesh snap.
				RE::NiPoint3 point = a_decision.position;
				using Fn = void(RE::TESObjectREFR*, RE::TESObjectCELL*, RE::TESWorldSpace*, float, RE::NiPoint3*);
				static REL::Relocation<Fn> snap{ REL::ID(37438) };
				snap(a_actor, cell, a_actor->GetWorldspace(), a_actor->GetAngleZ(), &point);
				spot = point;
				log += "; using the navmesh snap";
			}
			a_actor->SetPosition(*spot, true);
			SKSE::log::info("{} -> ({:.1f}, {:.1f}, {:.1f})", log, spot->x, spot->y, spot->z);
			return true;
		}

		// ---- player: "safe" and indoor "ground" wait for the end of the move (statics' collision may
		// still be loading when the arrival function runs; it is done by PositionPlayerEvent kFinish).

		std::optional<Game::Decision> g_playerFix;  // main thread only
		// 0.8 Door-Navmesh: the player was sent to the navmesh's cell at its approximate location while the triangle wasn't known; the
		// rest of the move (to the triangle's centroid, then the entry's placement) happens when the move has finished or, if the
		// cell loads later, when it has. main thread only
		std::optional<Game::Decision>                        g_playerNav;
		std::optional<std::chrono::steady_clock::time_point> g_playerNavSince;
		constexpr auto                                       kNavWaitLimit = std::chrono::seconds(120);
		std::optional<Game::Decision> g_playerFacing;  // main thread only: heading and tilt to set when the move is over
		// 0.9: a door-facing / door-away arrival at a Door-Navmesh triangle whose cell wasn't loaded at the end of the move: the player is
		// still at the stand-in, so the heading waits until the move to the triangle is done (or is given up).
		bool g_facingWaitsForNav{ false };

		// The heading/tilt of a patch-file entry, once the destination cell is loaded (a compass letter needs its north).
		void ApplyFacing(RE::PlayerCharacter* a_player, const Game::Decision& a_decision)
		{
			float heading = a_decision.angle.z;
			if (a_decision.doorFacing) {
				// 0.9: perpendicular to a door's plane, from where the player stands now (the move is over); heading 0 when no door is found.
				const auto result = Game::ResolveDoorFacing(*a_decision.doorFacing, a_player, a_player->GetPosition());
				heading = result.found ? result.heading : 0.0f;
			} else if (a_decision.compassDegrees) {
				heading = *a_decision.compassDegrees * 3.14159265358979323846f / 180.0f + Game::NorthRotation(a_player->GetParentCell());
			}
			const float tilt = a_decision.angle.x;
			a_player->SetAngle({ tilt, 0.0f, heading });
			a_player->SetHeading(heading);
			a_player->SetLooking(tilt);
			if (Game::Trace()) {
				SKSE::log::info("player facing set: heading {:.4f} rad, tilt {:.4f} rad", heading, tilt);
			}
		}
		// When the player's current move began (PositionPlayerEvent kPre), until its kFinish; main thread only.
		// A move older than kMoveLimit counts as over, so a missed kFinish can't hold NPC fixes forever.
		std::optional<std::chrono::steady_clock::time_point> g_playerMoveStart;
		constexpr auto                                       kMoveLimit = std::chrono::seconds(60);

		bool PlayerMoving()
		{
			return g_playerMoveStart && std::chrono::steady_clock::now() - *g_playerMoveStart < kMoveLimit;
		}

		// ---- NPCs: the door is used on an AI thread, often before the destination is loaded. The NPC is put at
		// the game's snap of the rule's point first; the spot is fixed on the main thread once its 3D (and so
		// its cell's collision) is loaded: right away if it is, else when it loads or the player's move ends.

		struct PendingNpc
		{
			Game::Decision decision;
			RE::NiPoint3   placedAt;     // where it was put; if it is elsewhere later, it has moved on
			std::uint64_t  serial{ 0 };  // so a newer door use isn't erased by an older fix
			std::chrono::steady_clock::time_point when;  // the door use
		};
		constexpr auto kSettleTime = std::chrono::seconds(2);  // the game may still be moving it (AI thread) this long
		std::mutex                                 g_npcLock;
		std::unordered_map<RE::FormID, PendingNpc> g_pendingNpcs;
		std::uint64_t                              g_npcSerial{ 0 };

		void QueueFixNpc(RE::FormID a_id);

		void FixNpc(RE::FormID a_id)  // main thread
		{
			std::optional<PendingNpc> pending;
			{
				const std::scoped_lock lock{ g_npcLock };
				if (const auto it = g_pendingNpcs.find(a_id); it != g_pendingNpcs.end()) {
					pending = it->second;
				}
			}
			if (!pending || PlayerMoving()) {
				return;  // nothing to do, or the player's move is loading cells: its kFinish retries
			}
			auto forget = [&] {
				const std::scoped_lock lock{ g_npcLock };
				if (const auto it = g_pendingNpcs.find(a_id); it != g_pendingNpcs.end() && it->second.serial == pending->serial) {
					g_pendingNpcs.erase(it);
				}
			};
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_id);
			if (!actor || actor->IsDeleted()) {
				forget();
				return;
			}
			const auto& decision = pending->decision;
			auto*       cell = actor->GetParentCell();
			const bool  sameCell = cell && (decision.interior ? cell == decision.interior : !cell->IsInteriorCell() && cell->GetRuntimeData().worldSpace == decision.world);
			const auto position = actor->GetPosition();
			if (!sameCell || std::hypot(position.x - pending->placedAt.x, position.y - pending->placedAt.y) > kMovedTolerance) {
				if (std::chrono::steady_clock::now() - pending->when < kSettleTime) {
					QueueFixNpc(a_id);  // the door's own move may not have happened yet: look again next frame
					return;
				}
				if (Game::Trace()) {
					SKSE::log::info("{} {}: has moved on since the door, placement left alone", Game::Name(actor), decision.rule->Label());
				}
				forget();
				return;
			}
			if (Settle(actor, decision, false)) {
				forget();
			} else if (Game::Trace()) {
				SKSE::log::info("{} {}: arrived, waiting for its 3D to load", Game::Name(actor), decision.rule->Label());
			}
			// else: waits for its 3D to load (TESObjectLoadedEvent) or the player's next arrival
		}

		void QueueFixNpc(RE::FormID a_id)
		{
			SKSE::GetTaskInterface()->AddTask([a_id] { FixNpc(a_id); });
		}

		void QueueAllNpcs()
		{
			std::vector<RE::FormID> ids;
			{
				const std::scoped_lock lock{ g_npcLock };
				for (const auto& [id, pending] : g_pendingNpcs) {
					ids.push_back(id);
				}
			}
			for (const auto id : ids) {
				QueueFixNpc(id);
			}
		}

		// 0.8: the second half of a player's Door-Navmesh arrival. False while the navmesh's cell still hasn't loaded (the caller keeps
		// waiting); true when it is over (moved to the triangle, or the triangle was refused and the player stays at the stand-in).
		bool FinishPlayerNav(RE::PlayerCharacter* a_player, const Game::Decision& a_decision)
		{
			const auto  result = Game::ResolveNavigation(a_decision.navPending);
			const auto& rule = *a_decision.rule;
			if (result.state == Game::NavResolution::State::kPending) {
				return false;
			}
			if (result.state == Game::NavResolution::State::kFailed) {
				SKSE::log::warn("{}: {}; the player stays at the navmesh's approximate location ({:.1f}, {:.1f}, {:.1f}) and the door's next entry is used from now on", rule.Label(),
					result.reason, a_player->GetPositionX(), a_player->GetPositionY(), a_player->GetPositionZ());
				return true;
			}
			Game::Decision fixed = a_decision;
			fixed.navPending.reset();
			fixed.position = result.point;
			auto*             cell = a_player->GetParentCell();
			RE::NiPoint3      spot = result.point;
			std::string       how = "the centroid";
			switch (rule.placement) {
			case Rules::Placement::kNavmesh: {
				using Fn = void(RE::TESObjectREFR*, RE::TESObjectCELL*, RE::TESWorldSpace*, float, RE::NiPoint3*);
				static REL::Relocation<Fn> snap{ REL::ID(37438) };
				snap(a_player, cell, a_player->GetWorldspace(), a_player->GetAngleZ(), &spot);
				how = "the navmesh snap of the centroid";
				break;
			}
			case Rules::Placement::kExact:
				break;
			case Rules::Placement::kGround:
				if (const auto land = LandHeight(cell, result.point)) {
					spot = { result.point.x, result.point.y, *land + kLift };
					how = "the terrain under the centroid";
					break;
				}
				[[fallthrough]];  // interior, or the land isn't loaded: like "safe"
			case Rules::Placement::kSafe:
				SKSE::log::info("{}: the player is at the navmesh's approximate location; {} placement around the centroid ({:.1f}, {:.1f}, {:.1f}) follows", rule.Label(),
					Rules::Name(rule.placement), result.point.x, result.point.y, result.point.z);
				a_player->SetPosition(result.point, true);  // so the cell around the centroid is the one Settle looks at
				Settle(a_player, fixed, true);
				return true;
			}
			a_player->SetPosition(spot, true);
			SKSE::log::info("{}: the player moved to {} ({:.1f}, {:.1f}, {:.1f})", rule.Label(), how, spot.x, spot.y, spot.z);
			return true;
		}

		class PositionSink : public RE::BSTEventSink<RE::PositionPlayerEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::PositionPlayerEvent* a_event, RE::BSTEventSource<RE::PositionPlayerEvent>*) override
			{
				if (!a_event) {
					return RE::BSEventNotifyControl::kContinue;
				}
				// EVENT_TYPE is a plain value (kPre = 0 ... kFinish = 4), not flags: compare, never all()/any().
				const auto type = a_event->type.get();
				if (type == RE::PositionPlayerEvent::EVENT_TYPE::kPre) {
					g_playerMoveStart = std::chrono::steady_clock::now();
				} else if (type == RE::PositionPlayerEvent::EVENT_TYPE::kFinish) {
					g_playerMoveStart.reset();
					if (g_playerFix) {
						const auto fix = *g_playerFix;
						g_playerFix.reset();
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							Settle(player, fix, true);
						}
					}
					if (g_playerNav) {
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							if (FinishPlayerNav(player, *g_playerNav)) {
								g_playerNav.reset();
								g_playerNavSince.reset();
							} else {
								g_facingWaitsForNav = g_playerFacing && g_playerFacing->doorFacing;
								SKSE::log::info("{}: the navmesh's cell hasn't loaded at the end of the move; the player waits at the stand-in for it", g_playerNav->rule->Label());
							}
						}
					}
					if (g_playerFacing && !g_facingWaitsForNav) {
						const auto facing = *g_playerFacing;
						g_playerFacing.reset();
						if (auto* player = RE::PlayerCharacter::GetSingleton()) {
							ApplyFacing(player, facing);
						}
					}
					Session::OnPlayerMoveFinished();
					QueueAllNpcs();  // NPCs that arrived with the player, or whose 3D loaded during the move
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		// 0.8: a cell finished loading while the player waits for a Door-Navmesh triangle's cell.
		class NavCellSink : public RE::BSTEventSink<RE::TESCellFullyLoadedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESCellFullyLoadedEvent* a_event, RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*) override
			{
				if (a_event && a_event->cell && g_playerNav && !PlayerMoving()) {
					if (g_playerNavSince && std::chrono::steady_clock::now() - *g_playerNavSince > kNavWaitLimit) {
						g_playerNav.reset();
						g_playerNavSince.reset();
						if (std::exchange(g_facingWaitsForNav, false)) {
							g_playerFacing.reset();
						}
					} else if (auto* player = RE::PlayerCharacter::GetSingleton()) {
						if (Game::ResolveNavigation(g_playerNav->navPending, a_event->cell).state != Game::NavResolution::State::kPending && FinishPlayerNav(player, *g_playerNav)) {
							g_playerNav.reset();
							g_playerNavSince.reset();
							if (std::exchange(g_facingWaitsForNav, false) && g_playerFacing) {
								const auto facing = *g_playerFacing;
								g_playerFacing.reset();
								ApplyFacing(player, facing);
							}
						}
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		class LoadedSink : public RE::BSTEventSink<RE::TESObjectLoadedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* a_event, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				if (a_event && a_event->loaded) {
					bool pending = false;
					{
						const std::scoped_lock lock{ g_npcLock };
						pending = g_pendingNpcs.contains(a_event->formID);
					}
					if (pending) {
						QueueFixNpc(a_event->formID);
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	namespace
	{
		void LogNpcArrival(RE::FormID a_actorId, const std::string& a_door, const std::string& a_expected, int a_seconds)
		{
			auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actorId);
			if (!actor) {
				SKSE::log::info("{:08X} after door {} (+{}s): not found any more, expected {}", a_actorId, a_door, a_seconds, a_expected);
				return;
			}
			const auto position = actor->GetPosition();
			auto* cell = actor->GetParentCell();
			SKSE::log::info("{} after door {} (+{}s): in {} (cellState {}) (world {}) ({:.1f}, {:.1f}, {:.1f}), process level {}, 3D {}, {}, expected {}", Game::Name(actor),
				a_door, a_seconds, Game::Name(cell), Game::CellState(cell), Game::Name(actor->GetWorldspace()), position.x, position.y, position.z,
				Game::ProcessLevel(actor), actor->Is3DLoaded() ? "loaded" : "not loaded", actor->IsDisabled() ? "disabled" : "enabled", a_expected);
		}
	}

	void TraceNpcArrival(RE::TESObjectREFR* a_actor, RE::TESObjectREFR* a_door, const Game::Decision& a_decision)
	{
		if (!a_actor || !a_door) {
			return;
		}
		const auto  id = a_actor->GetFormID();
		const auto  door = Game::Name(a_door);
		const auto& p = a_decision.position;
		const auto  expected = std::format("{} ({:.1f}, {:.1f}, {:.1f})", a_decision.interior ? Game::Name(a_decision.interior) : Game::Name(a_decision.world), p.x, p.y, p.z);
		// One short-lived thread per use (only with bTrace): the checks themselves run on the main thread.
		std::thread([id, door, expected] {
			std::this_thread::sleep_for(std::chrono::seconds(1));
			SKSE::GetTaskInterface()->AddTask([=] { LogNpcArrival(id, door, expected, 1); });
			std::this_thread::sleep_for(std::chrono::seconds(2));
			SKSE::GetTaskInterface()->AddTask([=] { LogNpcArrival(id, door, expected, 3); });
		}).detach();
	}

	void Install()
	{
		static PositionSink position;
		static LoadedSink   loaded;
		static NavCellSink  navCell;
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			player->AsPositionPlayerEventSource()->AddEventSink(&position);
		}
		if (auto* events = RE::ScriptEventSourceHolder::GetSingleton()) {
			events->AddEventSink<RE::TESObjectLoadedEvent>(&loaded);
			events->AddEventSink<RE::TESCellFullyLoadedEvent>(&navCell);
		}
	}

	void Reset()
	{
		g_playerFix.reset();
		g_playerNav.reset();
		g_playerNavSince.reset();
		g_playerFacing.reset();
		g_facingWaitsForNav = false;
		g_playerMoveStart.reset();
		const std::scoped_lock lock{ g_npcLock };
		g_pendingNpcs.clear();
	}

	void NoteArrival(const Game::Decision& a_decision)
	{
		if (a_decision.applyFacing) {
			g_facingWaitsForNav = false;
			g_playerFacing = a_decision;
		}
	}

	std::optional<float> FloorBelow(RE::Actor* a_actor, const RE::NiPoint3& a_from, float a_maxDrop)
	{
		const auto physics = a_actor ? PhysicsFor(a_actor, a_actor->GetParentCell()) : std::nullopt;
		if (!physics) {
			return std::nullopt;
		}
		const auto hit = Ray(*physics, { a_from.x, a_from.y, a_from.z + 16.0f }, { a_from.x, a_from.y, a_from.z - a_maxDrop });
		return hit ? std::optional<float>(hit->z) : std::nullopt;
	}

	NavmeshProbe ProbeNavmesh(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point)
	{
		NavmeshProbe probe;
		const auto   triangles = NavmeshOf(CellsAround(a_cell, a_point));
		if (triangles.empty()) {
			return probe;
		}
		probe.any = true;
		probe.on = OnNavmesh(triangles, a_point);
		float best = std::numeric_limits<float>::max();
		for (const auto& [a, b, c, mesh, index, count] : triangles) {
			best = std::min(best, (ClosestOnTriangle(a_point, a, b, c) - a_point).Length());
		}
		probe.distance = best;
		return probe;
	}

	NavmeshHit FindNavmeshTriangle(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_point)
	{
		NavmeshHit hit;
		const auto triangles = NavmeshOf(CellsAround(a_cell, a_point));
		hit.any = !triangles.empty();
		if (const auto* on = TriangleOn(triangles, a_point)) {
			hit.on = true;
			hit.mesh = on->mesh;
			hit.triangle = on->index;
			hit.triangleCount = on->count;
		}
		return hit;
	}

	SpotCheck CheckSpot(RE::Actor* a_actor, RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_target)
	{
		SpotCheck check;
		check.feet = a_target;
		const auto physics = a_actor ? PhysicsFor(a_actor, a_cell) : std::nullopt;
		if (!physics) {
			check.reason = "no floor: the area's collision isn't loaded";
			return check;
		}
		// A ray from 128 above the target; if that meets something more than 48 above it (a ceiling or roof over a low room), look again
		// from just above the target.
		auto floor = Ray(*physics, { a_target.x, a_target.y, a_target.z + 128.0f }, { a_target.x, a_target.y, a_target.z - kFloorBelow });
		if (floor && floor->z > a_target.z + 48.0f) {
			if (const auto lower = Ray(*physics, { a_target.x, a_target.y, a_target.z + 24.0f }, { a_target.x, a_target.y, a_target.z - kFloorBelow })) {
				floor = lower;
			}
		}
		if (!floor) {
			check.reason = "no floor under it";
			return check;
		}
		check.floorZ = floor->z;
		check.feet = { floor->x, floor->y, floor->z + kLift };
		check.navmesh = FindNavmeshTriangle(a_cell, *floor);
		std::string why;
		if (!Fits(*physics, a_cell, check.feet, &why)) {
			check.reason = "no room: " + why;
		} else if (!check.navmesh.on) {
			check.reason = check.navmesh.any ? "not on the navmesh" : "no navmesh loaded here";
		} else {
			check.safe = true;
		}
		return check;
	}

	namespace
	{
		std::uint32_t TriangleOfPortal(const RE::BSNavmeshTriangleDoorPortal& a_portal) { return a_portal.owningTriangleIndex; }
		std::uint32_t TriangleOfPortal(const RE::BSNavmeshClosedDoorInfo& a_portal) { return a_portal.triangleIndex; }
	}

	PortalInfo FindDoorPortal(RE::TESObjectCELL* a_cell, RE::TESObjectREFR* a_door)
	{
		PortalInfo info;
		if (!a_cell || !a_door) {
			return info;
		}
		const auto position = a_door->GetPosition();
		const auto doorId = a_door->GetFormID();
		const auto handle = a_door->GetHandle().native_handle();
		const auto pathingDoorTable = REL::Relocation<std::uintptr_t>{ RE::VTABLE_PathingDoor[0] }.address();

		struct Candidate
		{
			RE::NavMesh*  mesh{ nullptr };
			std::uint32_t triangle{ 0 };
			RE::FormID    door{ 0 };
			bool          closed{ false };
			bool          unknown{ false };
			float         distance{ 0.0f };
		};
		std::optional<Candidate> identity;
		std::optional<Candidate> nearest;

		bool anyNavmesh = false;
		for (auto* cell : CellsAround(a_cell, position)) {
			const auto* meshes = cell->GetRuntimeData().navMeshes;
			if (!meshes) {
				continue;
			}
			anyNavmesh = true;
			for (const auto& mesh : meshes->navMeshes) {
				if (!mesh) {
					continue;
				}
				++info.meshes;
				auto look = [&](const auto& a_portals, bool a_closed) {
					for (const auto& portal : a_portals) {
						auto* base = portal.door.get();
						if (!base) {
							continue;
						}
						Candidate c{ mesh.get(), 0, 0, a_closed, false, 0.0f };
						c.triangle = TriangleOfPortal(portal);
						if (*reinterpret_cast<const std::uintptr_t*>(base) != pathingDoorTable) {
							c.unknown = true;
						} else {
							const auto* door = static_cast<const RE::PathingDoor*>(base);
							c.door = door->unk10;
							if (door->unk10 == doorId || (handle && door->refHandle == handle)) {
								if (!identity) {
									identity = c;
								}
								continue;
							}
						}
						if (c.triangle < mesh->triangles.size()) {
							const auto& t = mesh->triangles[c.triangle];
							const auto& v = mesh->vertices;
							if (t.vertices[0] < v.size() && t.vertices[1] < v.size() && t.vertices[2] < v.size()) {
								const auto centre = (v[t.vertices[0]].location + v[t.vertices[1]].location + v[t.vertices[2]].location) / 3.0f;
								c.distance = (centre - position).Length();
								if (c.distance <= 512.0f && (!nearest || c.distance < nearest->distance)) {
									nearest = c;
								}
							}
						}
					}
				};
				look(mesh->doorPortals, false);
				look(mesh->closedDoors, true);
			}
		}
		if (!anyNavmesh) {
			return info;  // kCellNotLoaded
		}
		const auto chosen = identity ? identity : nearest;
		if (!chosen) {
			info.kind = PortalInfo::Kind::kNone;
			return info;
		}
		info.kind = PortalInfo::Kind::kFound;
		info.mesh = chosen->mesh->GetFormID();
		info.triangle = chosen->triangle;
		info.triangleCount = static_cast<std::uint32_t>(chosen->mesh->triangles.size());
		info.triangleExists = chosen->triangle < info.triangleCount;
		info.sameDoor = identity.has_value();
		info.portalDoor = chosen->door;
		info.closedList = chosen->closed;
		info.unknownType = chosen->unknown;
		info.distance = chosen->distance;
		return info;
	}

	void Apply(const Game::Decision& a_decision, RE::TESObjectREFR* a_actor, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world,
		float a_rotZ, RE::NiPoint3* a_io, SnapFn* a_vanilla)
	{
		const auto& rule = *a_decision.rule;
		const bool  isPlayer = a_actor && a_actor->IsPlayerRef();
		const auto  who = Game::Name(a_actor);

		if (a_decision.navPending && isPlayer) {
			// 0.8 Door-Navmesh, triangle not known yet: arrive at the navmesh's approximate location (the game's own snap, so the player is on
			// the navmesh if its cell is there), then move to the triangle's centroid when the cell has loaded (FinishPlayerNav).
			*a_io = a_decision.position;
			a_vanilla(a_actor, a_cell, a_world, a_rotZ, a_io);
			g_playerNav = a_decision;
			g_playerNavSince = std::chrono::steady_clock::now();
			SKSE::log::info("{} {}: navmesh triangle not known yet; stand-in at ({:.1f}, {:.1f}, {:.1f}), the move to the triangle follows once its cell has loaded", who,
				rule.Label(), a_io->x, a_io->y, a_io->z);
			return;
		}

		switch (rule.placement) {
		case Rules::Placement::kNavmesh:
			// What every door does; *a_io is already the arrival point (the player's, after the move's settle).
			a_vanilla(a_actor, a_cell, a_world, a_rotZ, a_io);
			if (Game::Trace()) {
				SKSE::log::info("{} {}: navmesh snap -> ({:.1f}, {:.1f}, {:.1f})", who, rule.Label(), a_io->x, a_io->y, a_io->z);
			}
			return;
		case Rules::Placement::kExact:
			*a_io = a_decision.position;
			if (Game::Trace()) {
				SKSE::log::info("{} {}: exact ({:.1f}, {:.1f}, {:.1f})", who, rule.Label(), a_io->x, a_io->y, a_io->z);
			}
			return;
		case Rules::Placement::kGround:
			if (const auto land = LandHeight(a_cell, a_decision.position)) {
				*a_io = { a_decision.position.x, a_decision.position.y, *land + kLift };
				if (Game::Trace()) {
					SKSE::log::info("{} {}: ground, terrain at {:.1f} -> ({:.1f}, {:.1f}, {:.1f})", who, rule.Label(), *land, a_io->x, a_io->y, a_io->z);
				}
				return;
			}
			break;  // interior, or the land isn't loaded: below
		case Rules::Placement::kSafe:
			break;
		}

		// "safe", or "ground" without terrain data: a stand-in now, the real spot once the actor has arrived.
		if (isPlayer) {
			*a_io = a_decision.position;
			g_playerFix = a_decision;
			return;
		}
		*a_io = a_decision.position;
		a_vanilla(a_actor, a_cell, a_world, a_rotZ, a_io);
		if (!a_actor) {
			return;
		}
		const auto id = a_actor->GetFormID();
		{
			const std::scoped_lock lock{ g_npcLock };
			g_pendingNpcs[id] = PendingNpc{ a_decision, *a_io, ++g_npcSerial, std::chrono::steady_clock::now() };
		}
		if (Game::Trace()) {
			SKSE::log::info("{} {}: put at the navmesh snap ({:.1f}, {:.1f}, {:.1f}) for now; {} placement once it has arrived", who, rule.Label(),
				a_io->x, a_io->y, a_io->z, Rules::Name(rule.placement));
		}
		QueueFixNpc(id);
	}
}
