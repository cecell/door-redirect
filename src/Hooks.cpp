#include "Hooks.h"

#include "Game.h"
#include "Placement.h"
#include "PlannerGuard.h"
#include "Session.h"

#include <intrin.h>

namespace Hooks
{
	namespace
	{
		// AE Address Library IDs and call-site offsets, verified in 1.6.1170 and 1.7.104: the same IDs and the same offsets inside
			// each function on both (docs/research/door-redirect-1.6.1170-port.md). Each site is re-checked at runtime.
		constexpr std::uint64_t kDoPlayerTeleport = 17924;  // builds the player's PLAYER_TARGET_LOC
		constexpr std::uint64_t kQueueTargetLoc = 40442;    // PlayerCharacter: store it, processed next frame
		constexpr std::uint64_t kDoorArrival = 17927;       // the door's arrivalFunc
		constexpr std::uint64_t kDoorActivate = 17922;      // TESObjectDOOR::Activate
		constexpr std::uint64_t kTeleportCell = 12974;      // DoorTeleportData -> linked door's cell
		constexpr std::uint64_t kTeleportWorld = 12976;     // ... -> its worldspace (null for an interior)
		constexpr std::uint64_t kTeleportPosition = 12972;  // ... -> &position
		constexpr std::uint64_t kTeleportRotation = 12973;  // ... -> &rotation
		constexpr std::uint64_t kNavmeshSnap = 37438;       // actor, cell, world, rotZ, NiPoint3* in/out

		std::uintptr_t Address(std::uint64_t a_id)
		{
			return REL::Relocation<std::uintptr_t>{ REL::ID(a_id) }.address();
		}

		// A 5-byte call at a_site whose target is a_expected, or another mod's hook (outside the game's code).
		bool CheckCall(std::uintptr_t a_site, std::uintptr_t a_expected, std::string_view a_what)
		{
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(a_site);
			if (bytes[0] != 0xE8) {
				SKSE::log::error("{}: expected a call at {:X}, found byte {:02X}", a_what, a_site, bytes[0]);
				return false;
			}
			std::int32_t displacement;
			std::memcpy(&displacement, bytes + 1, sizeof(displacement));
			const auto target = a_site + 5 + static_cast<std::intptr_t>(displacement);
			const auto text = REL::Module::get().segment(REL::Segment::textx);
			const bool inGame = target >= text.address() && target < text.address() + text.size();
			if (target != a_expected && inGame) {
				SKSE::log::error("{}: the call at {:X} goes to {:X}, expected {:X}", a_what, a_site, target, a_expected);
				return false;
			}
			if (target != a_expected) {
				SKSE::log::info("{}: already hooked by another mod; chaining", a_what);
			}
			return true;
		}

		// ---------------------------------------------------------------------------------------------
		// Placement, shared by both paths: the rule decides what replaces the navmesh snap.

		// Set while a redirected arrival runs (player: inside our arrivalFunc wrapper).
		thread_local const Game::Decision* t_placing = nullptr;

		// NPC path: the door use being processed on this thread (set by the Activate hook).
		struct NpcUse
		{
			RE::TESObjectREFR*            door{ nullptr };
			RE::TESObjectREFR*            actor{ nullptr };
			bool                          decided{ false };
			std::optional<Game::Decision> decision;
		};
		thread_local NpcUse* t_npc = nullptr;

		// bTrace only (0.5, ghost-door logging): the vanilla linked partners of doors that had a redirected NPC use, and when.
		// key = partner door's form ID, value = the redirected door's form ID.
		PlannerGuard::RecentMarks g_recentPartners;
		constexpr auto            kGhostWindow = std::chrono::seconds(5);

		// Decided on the first destination read, i.e. only on the pass that actually teleports
		// (the first Activate of a high-process NPC only starts its fade).
		const Game::Decision* NpcDecision()
		{
			if (!t_npc) {
				return nullptr;
			}
			if (!t_npc->decided) {
				t_npc->decided = true;
				t_npc->decision = Game::Redirect(t_npc->door, t_npc->actor);
				if (t_npc->decision && Game::Trace() && t_npc->door) {
					if (const auto partner = Game::LinkedDoor(t_npc->door)) {
						g_recentPartners.Mark(partner->GetFormID(), t_npc->door->GetFormID(), std::chrono::steady_clock::now());
					}
				}
			}
			return t_npc->decision ? &*t_npc->decision : nullptr;
		}

		template <int N>
		struct NavmeshSnap
		{
			static void thunk(RE::TESObjectREFR* a_actor, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world, float a_rotZ, RE::NiPoint3* a_io)
			{
				const Game::Decision* decision = t_placing ? t_placing : (t_npc && t_npc->decided && t_npc->decision ? &*t_npc->decision : nullptr);
				if (decision) {
					Placement::Apply(*decision, a_actor, a_cell, a_world, a_rotZ, a_io, reinterpret_cast<Placement::SnapFn*>(func.address()));
				} else {
					func(a_actor, a_cell, a_world, a_rotZ, a_io);
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// ---------------------------------------------------------------------------------------------
		// Player.

		struct PendingArrival
		{
			RE::FormID     door{ 0 };
			Game::Decision decision;
		};
		std::optional<PendingArrival> g_pending;  // main thread only
		REL::Relocation<void(std::int64_t)> g_vanillaArrival;

		void Arrival(std::int64_t a_data)
		{
			const auto*                   door = reinterpret_cast<RE::TESObjectREFR*>(a_data);
			std::optional<Game::Decision> decision;
			if (g_pending && door && door->GetFormID() == g_pending->door) {
				decision = g_pending->decision;
			}
			g_pending.reset();
			if (decision) {
				Placement::NoteArrival(*decision);
			}
			t_placing = decision ? &*decision : nullptr;
			g_vanillaArrival(a_data);  // navmesh snap (ours if redirected), re-place, follower fades, close sound
			t_placing = nullptr;
		}

		struct QueuePlayerMove
		{
			static void thunk(RE::PlayerCharacter* a_player, RE::PLAYER_TARGET_LOC* a_loc)
			{
				auto* door = a_loc ? reinterpret_cast<RE::TESObjectREFR*>(a_loc->arrivalFuncData) : nullptr;
				if (door && a_loc->arrivalFunc == reinterpret_cast<RE::PLAYER_TARGET_LOC::ArrivalFunc_t*>(g_vanillaArrival.address())) {
					Session::NoteDoorUse(door);  // for `dr tp-door-dest`
					// An armed `dr add-door` takes this door (and sends the player back to the saved spot) before any rule applies.
					auto decision = Session::CaptureDoor(door);
					if (!decision) {
						decision = Game::Redirect(door, a_player);
					}
					if (decision) {
						a_loc->world = decision->world;
						a_loc->interior = decision->interior;
						a_loc->location = decision->position;
						a_loc->angle = decision->angle;
						a_loc->arrivalFunc = &Arrival;
						if (decision->interior) {
							// What the game does for an interior destination (17924+0x199).
							RE::ProcessLists::GetSingleton()->updateActorsInPlayerCell = true;
						}
						g_pending = PendingArrival{ door->GetFormID(), *decision };
					}
				}
				func(a_player, a_loc);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// ---------------------------------------------------------------------------------------------
		// NPCs.

		// ---- 0.5 diagnostics (bTrace only): one line before and one after each NPC use of a door that has a rule, or whose
		// vanilla linked door has one (docs/research/npc-door-arrival-1.7.104.md section 7).

		std::string CellText(RE::TESObjectCELL* a_cell)
		{
			return a_cell ? std::format("{} (cellState {})", Game::Name(a_cell), Game::CellState(a_cell)) : "none";
		}

		std::string DestText(const Game::Decision& a_decision)
		{
			auto*       cell = a_decision.interior ? a_decision.interior : Game::ExteriorCell(a_decision.world, a_decision.position);
			const auto& p = a_decision.position;
			return std::format("{} ({:.1f}, {:.1f}, {:.1f})", CellText(cell), p.x, p.y, p.z);
		}

		std::string RuleText(RE::FormID a_door)
		{
			const auto active = Game::ActiveFor(a_door);
			return active ? std::format("{}#{}", active->file, active->index) : "none";
		}

		// a_decision: the real decision (after the call), else a preview of what the rule says (before it).
		void LogDoorUse(std::string_view a_phase, RE::TESObjectREFR* a_actor, RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_partner,
			const Game::Decision* a_decision, bool a_decided, std::uintptr_t a_caller)
		{
			std::string destination;
			if (a_decision) {
				destination = std::format("{} {}", a_decided ? "redirect to" : "rule says", DestText(*a_decision));
			} else if (a_phase == "after" && !a_decided) {
				destination = "none read (no teleport on this pass, e.g. the fade pass)";
			} else if (a_partner) {
				destination = std::format("vanilla, the linked door's cell {}", CellText(a_partner->GetParentCell()));
			} else {
				destination = "unknown (no linked door in memory)";
			}
			auto* cell = a_actor->GetParentCell();
			SKSE::log::info("door use {}: {} door {} (rule {}), linked door {} (rule {}); process level {}; actor in {}; 3D {}; destination {}; caller RVA 0x{:X}",
				a_phase, Game::Name(a_actor), Game::Name(a_door), RuleText(a_door->GetFormID()), a_partner ? Game::Name(a_partner) : "none",
				a_partner ? RuleText(a_partner->GetFormID()) : "-", Game::ProcessLevel(a_actor), CellText(cell),
				a_actor->Is3DLoaded() ? "loaded" : "not loaded", destination, a_caller);
		}

		struct DoorActivate
		{
			static bool thunk(RE::TESObjectDOOR* a_this, RE::TESObjectREFR* a_target, RE::TESObjectREFR* a_activator, std::uint8_t a_arg3,
				RE::TESBoundObject* a_object, std::int32_t a_count)
			{
				const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - REL::Module::get().base();
				if (!a_activator || a_activator->IsPlayerRef()) {
					return func(a_this, a_target, a_activator, a_arg3, a_object, a_count);
				}
				NpcUse use{ a_target, a_activator };
				RE::NiPointer<RE::TESObjectREFR> partner;
				bool                             diagnose = false;
				if (a_target && Game::Trace()) {
					partner = Game::LinkedDoor(a_target);
					diagnose = Game::HasRule(a_target->GetFormID()) || (partner && Game::HasRule(partner->GetFormID()));
					if (diagnose) {
						const auto preview = Game::RedirectForPlanner(a_target->GetFormID(), a_target->GetHandle().native_handle());
						LogDoorUse("before", a_activator, a_target, partner.get(), preview ? &*preview : nullptr, false, caller);
					}
				}
				auto* previous = t_npc;
				t_npc = &use;
				const bool result = func(a_this, a_target, a_activator, a_arg3, a_object, a_count);
				t_npc = previous;
				if (diagnose) {
					LogDoorUse("after", a_activator, a_target, partner.get(), use.decision ? &*use.decision : nullptr, use.decided, caller);
				}
				if (Game::Trace() && use.decided && use.decision) {
					Placement::TraceNpcArrival(a_activator, a_target, *use.decision);  // diagnostics: where the NPC is 1 s and 3 s later
				}
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct NpcCell
		{
			static RE::TESObjectCELL* thunk(void* a_data)
			{
				if (const auto* d = NpcDecision()) {
					return d->interior ? d->interior : Game::ExteriorCell(d->world, d->position);
				}
				return func(a_data);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct NpcWorld
		{
			static RE::TESWorldSpace* thunk(void* a_data)
			{
				if (const auto* d = NpcDecision()) {
					return d->world;
				}
				return func(a_data);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct NpcPosition
		{
			static RE::NiPoint3* thunk(void* a_data)
			{
				if (t_npc && t_npc->decided && t_npc->decision) {
					return &t_npc->decision->position;
				}
				return func(a_data);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		template <int N>
		struct NpcRotation
		{
			static RE::NiPoint3* thunk(void* a_data)
			{
				if (t_npc && t_npc->decided && t_npc->decision) {
					return &t_npc->decision->angle;
				}
				return func(a_data);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// ---------------------------------------------------------------------------------------------
		// NPC route planner (0.3; docs/research/npc-door-pathing-1.7.104.md section 7 (a1), PATHING_SPEC.md).
		//
		// The navmesh-info A* (BSNavmeshInfoSearch::GetNeighbors, ID 90542) asks each PathingDoor on an edge for the
		// location on its far side through vtable slot 0xB = ID 30821. Real signatures (read from the 1.7.104 code):
		//   30821  bool(PathingDoor* this, BSPathingLocation* out)    out = copy of this+0x48; false = no edge
		//   30640  BSPathingLocation*(Pathing* p, BSPathingLocation* out, const NiPoint3* pos, TESObjectCELL* cell, TESWorldSpace* world)
		//          p = *[ID 401037]; builds *out (never releases anything in it: the buffer must start zeroed); returns out.
		//          30682 inside it uses the world's id and the position's grid cell when world is non-null (cell is not read
		//          then), else the cell's own id (interior). 30821 passes the linked door's parentCell and GetWorldSpace().
		//   90351  BSPathingLocation*(BSPathingLocation* dst, const BSPathingLocation* src)   copy-assign (refcounted cell)
		//   90350  void(BSPathingLocation*)                                                    release the cell reference
		//   90366  bool(BSPathingLocation*)   the planner's own "is this location usable" test, run on 30821's result
		// If 30821 or the check fails, 90542 drops the door as an edge.
		namespace Planner
		{
			constexpr std::uint64_t kBackwardLocation = 30821;
			constexpr std::uint64_t kBuildLocation = 30640;
			constexpr std::uint64_t kAssignLocation = 90351;
			constexpr std::uint64_t kDestroyLocation = 90350;
			constexpr std::uint64_t kLocationValid = 90366;
			constexpr std::uint64_t kPathingPointer = 401037;  // data: the pathing manager pointer
			constexpr std::size_t   kSlot = 0xB;

			using BuildFn = RE::BSPathingLocation*(void*, RE::BSPathingLocation*, const RE::NiPoint3*, RE::TESObjectCELL*, RE::TESWorldSpace*);
			using AssignFn = RE::BSPathingLocation*(RE::BSPathingLocation*, const RE::BSPathingLocation*);
			using DestroyFn = void(RE::BSPathingLocation*);
			using ValidFn = bool(RE::BSPathingLocation*);

			REL::Relocation<BuildFn>    g_build;
			REL::Relocation<AssignFn>   g_assign;
			REL::Relocation<DestroyFn>  g_destroy;
			REL::Relocation<ValidFn>    g_valid;
			REL::Relocation<std::uintptr_t> g_pathing;

			PlannerGuard::Throttle g_traceThrottle;  // trace lines: once per door per 10 s
			PlannerGuard::Throttle g_onceThrottle;   // warnings and failures: once per door

			// The first bytes of a function, -1 = any (a rip-relative displacement).
			bool PrologueMatches(std::uint64_t a_id, std::initializer_list<int> a_bytes, std::string_view a_what)
			{
				const auto* code = reinterpret_cast<const std::uint8_t*>(Address(a_id));
				std::size_t i = 0;
				for (const int expected : a_bytes) {
					if (expected >= 0 && code[i] != expected) {
						SKSE::log::error("planner: {} (ID {}): byte {} is {:02X}, expected {:02X}", a_what, a_id, i, code[i], expected);
						return false;
					}
					++i;
				}
				return true;
			}

			bool Redirect(RE::PathingDoor* a_this, RE::BSPathingLocation* a_out, bool a_vanilla)
			{
				const RE::FormID doorId = a_this->unk10;  // the PathingDoor's copy of the door's form ID (30821 resolves it with 30690)
				const auto       decision = Game::RedirectForPlanner(doorId, a_this->refHandle);  // refHandle was filled in by the original
				if (!decision) {
					return a_vanilla;
				}
				const auto now = std::chrono::steady_clock::now();
				const auto& pos = decision->position;
				if (!PlannerGuard::PositionOk(pos.x, pos.y, pos.z) || (!decision->interior && !decision->world)) {
					if (g_onceThrottle.Allow(doorId, now, PlannerGuard::Throttle::Clock::duration::max())) {
						SKSE::log::warn("planner: door {:08X}: {}: destination ({}, {}, {}) is not a usable position; NPC routes keep the vanilla destination",
							doorId, decision->rule->Label(), pos.x, pos.y, pos.z);
					}
					return a_vanilla;
				}
				auto* pathing = *reinterpret_cast<void**>(g_pathing.address());
				if (!pathing) {
					return a_vanilla;
				}

				// Exactly what 30821 does for the vanilla linked door, with the rule's destination instead.
				alignas(8) std::byte storage[sizeof(RE::BSPathingLocation)]{};
				auto*                temp = reinterpret_cast<RE::BSPathingLocation*>(storage);
				g_build(pathing, temp, &pos, decision->interior, decision->interior ? nullptr : decision->world);
				const bool usable = g_valid(temp);
				if (usable) {
					g_assign(a_out, temp);
				}
				g_destroy(temp);

				if (!usable) {
					if (g_onceThrottle.Allow(doorId ^ 0x80000000u, now, PlannerGuard::Throttle::Clock::duration::max())) {
						SKSE::log::info("planner: door {:08X}: {}: no navmesh at the destination ({:.1f}, {:.1f}, {:.1f}); NPC routes drop this door", doorId,
							decision->rule->Label(), pos.x, pos.y, pos.z);
					}
					return false;
				}
				if (Game::Trace() && g_traceThrottle.Allow(doorId, now, std::chrono::seconds(10))) {
					SKSE::log::info("planner: door {:08X}: {}: far side is {} ({:.1f}, {:.1f}, {:.1f})", doorId, decision->rule->Label(),
						decision->interior ? Game::Name(decision->interior) : Game::Name(decision->world), pos.x, pos.y, pos.z);
				}
				return true;
			}

			// ---- 0.5: reverse-aware planning (docs/research/npc-door-arrival-1.7.104.md sections 1 and 4).
			// 90542 (BSNavmeshInfoSearch::GetNeighbors) expands a navmesh info's doors and asks each one for its far side
			// (slot 0xB) on the same thread. In 90441's second, reverse search (search+0x235 != 0) the door D it expands is
			// the goal side's own exit door, and the engine later turns D into its vanilla partner L (slot 0xF, 30825): the
			// plan walks to L and uses it. So in a reverse search the edge only depends on L.
			constexpr std::uint64_t kNeighbours = 90542;
			constexpr std::size_t   kReverseByte = 0x235;

			struct SearchState
			{
				const void* search{ nullptr };
				bool        reverse{ false };
			};
			thread_local SearchState t_search;
			bool                     g_reverseWanted = false;  // bPlannerReverse, read at install
			PlannerGuard::Throttle   g_reverseThrottle;        // reverse trace lines: once per door per 10 s

			// False = drop this door as an edge (L is redirected for NPCs somewhere other than D's cell).
			bool ReverseEdgeKept(RE::PathingDoor* a_this)
			{
				RE::NiPointer<RE::TESObjectREFR> door;
				if (!a_this->refHandle || !RE::TESObjectREFR::LookupByHandle(a_this->refHandle, door) || !door) {
					return true;
				}
				RE::RefHandle linkedHandle = 0;
				const auto    linked = Game::LinkedDoor(door.get(), &linkedHandle);
				if (!linked) {
					return true;
				}
				const auto decision = Game::RedirectForPlanner(linked->GetFormID(), linkedHandle);  // who: "player" never counts
				if (!decision) {
					return true;
				}
				if (!PlannerGuard::DropReverseEdge(true, Game::DecisionLeadsInto(*decision, door->GetParentCell()))) {
					return true;
				}
				if (Game::Trace() && g_reverseThrottle.Allow(door->GetFormID(), std::chrono::steady_clock::now(), std::chrono::seconds(10))) {
					SKSE::log::info("planner (reverse): door {:08X}: entry door {:08X} is redirected to {}: route through it dropped", door->GetFormID(),
						linked->GetFormID(),
						decision->interior ? Game::Name(decision->interior) : Game::Name(decision->world));
				}
				return false;
			}

			struct BackwardLocation
			{
				static bool thunk(RE::PathingDoor* a_this, RE::BSPathingLocation* a_out)
				{
					const bool vanilla = func(a_this, a_out);
					if (g_reverseWanted && t_search.search && t_search.reverse) {
						// D's own rule never applies here; only L decides whether the edge exists. A false leaves *a_out as the
						// original wrote it: 90542 destroys both locations when a door is skipped.
						return vanilla && ReverseEdgeKept(a_this);
					}
					return Redirect(a_this, a_out, vanilla);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			// The search function itself, one thunk per distinct vtable slot. Returns rax unchanged.
			template <int N>
			struct Neighbours
			{
				static std::uint64_t thunk(void* a_search, void* a_node, void* a_out)
				{
					const SearchState previous = t_search;
					t_search = { a_search, *(reinterpret_cast<const std::uint8_t*>(a_search) + kReverseByte) != 0 };
					const auto result = func(a_search, a_node, a_out);
					t_search = previous;
					return result;
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			template <int N>
			void HookNeighbours(std::uintptr_t a_slotAddress)
			{
				auto* slot = reinterpret_cast<std::uintptr_t*>(a_slotAddress);
				Neighbours<N>::func = *slot;
				REL::safe_write(a_slotAddress, reinterpret_cast<std::uintptr_t>(&Neighbours<N>::thunk));
			}

			bool InGameCode(std::uintptr_t a_address)
			{
				const auto text = REL::Module::get().segment(REL::Segment::textx);
				return a_address >= text.address() && a_address < text.address() + text.size();
			}

			// The vtable's RTTI class name must be a_mangled (".?AVName@@"): complete object locator at [vtable-8], its type
			// descriptor RVA at +12, the name at +16 of the descriptor.
			bool VtableIsClass(std::uintptr_t a_vtable, std::string_view a_mangled)
			{
				const auto base = REL::Module::get().base();
				const auto rdata = REL::Module::get().segment(REL::Segment::rdata);
				const auto data = REL::Module::get().segment(REL::Segment::data);
				const auto locator = *reinterpret_cast<const std::uintptr_t*>(a_vtable - 8);
				if (locator < rdata.address() || locator + 16 > rdata.address() + rdata.size()) {
					return false;
				}
				const auto descriptor = base + *reinterpret_cast<const std::uint32_t*>(locator + 12);
				if (descriptor < data.address() || descriptor + 16 + a_mangled.size() + 1 > data.address() + data.size()) {
					return false;
				}
				return std::string_view(reinterpret_cast<const char*>(descriptor + 16), a_mangled.size() + 1) == std::string_view(a_mangled.data(), a_mangled.size() + 1);
			}

			// "installed (n slots)" or why not. A failure leaves t_search unset, so the planner hook then behaves as in 0.4.
			std::string InstallReverse()
			{
				struct Table
				{
					std::uint64_t    id;
					std::string_view rtti;  // includes the terminating NUL via the literal
					std::string_view name;
					std::size_t      slots[2];
				};
				// 245683 slot 5 is the same memory as 245685 slot 1: BSNavmeshInfoSearch's vtable has 4 entries and the next
				// vtable starts right behind it. Slots are de-duplicated by address.
				const std::array<Table, 2> tables{ {
					{ 245683, ".?AVBSNavmeshInfoSearch@@", "BSNavmeshInfoSearch", { 1, 5 } },
					{ 245685, ".?AVBSPrecomputedNavmeshInfoSearch@@", "BSPrecomputedNavmeshInfoSearch", { 1, 1 } },
				} };
				const auto original = Address(kNeighbours);
				const auto* code = reinterpret_cast<const std::uint8_t*>(original);
				constexpr std::uint8_t kPrologue[] = { 0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56 };
				constexpr std::uint8_t kReverseTest[] = { 0x80, 0xBE, 0x35, 0x02, 0x00, 0x00, 0x00 };  // cmp byte ptr [rsi+235h], 0
				if (std::memcmp(code, kPrologue, sizeof(kPrologue)) != 0 || std::memcmp(code + 0x3CE, kReverseTest, sizeof(kReverseTest)) != 0) {
					SKSE::log::error("planner: GetNeighbors (ID {}): the prologue or the reverse-flag test at +0x3CE doesn't match 1.6.1170 / 1.7.104", kNeighbours);
					return "NOT installed (GetNeighbors doesn't match 1.6.1170 / 1.7.104)";
				}
				std::vector<std::uintptr_t> slots;  // slot addresses, unique
				for (const auto& table : tables) {
					const auto vtable = Address(table.id);
					if (!VtableIsClass(vtable, table.rtti)) {
						SKSE::log::error("planner: vtable ID {} is not {} (RTTI)", table.id, table.name);
						return "NOT installed (a search vtable isn't the expected class)";
					}
					for (const auto slot : table.slots) {
						const auto address = vtable + slot * sizeof(std::uintptr_t);
						const auto current = *reinterpret_cast<const std::uintptr_t*>(address);
						if (current != original && InGameCode(current)) {
							SKSE::log::error("planner: {} slot {} holds {:X}, expected {:X} (ID {})", table.name, slot, current, original, kNeighbours);
							continue;
						}
						if (current != original) {
							SKSE::log::info("planner: {} slot {} is already hooked by another mod; chaining", table.name, slot);
						}
						if (std::ranges::find(slots, address) == slots.end()) {
							slots.push_back(address);
						}
					}
					// Any other slot of these two vtables that holds the function (the first 8 entries: 245683's own are 0..3).
					for (std::size_t slot = 0; slot < 8; ++slot) {
						const auto address = vtable + slot * sizeof(std::uintptr_t);
						if (*reinterpret_cast<const std::uintptr_t*>(address) == original && std::ranges::find(slots, address) == slots.end()) {
							SKSE::log::info("planner: {} slot {} also holds GetNeighbors", table.name, slot);
							slots.push_back(address);
						}
					}
				}
				if (slots.empty()) {
					return "NOT installed (no vtable slot holds GetNeighbors)";
				}
				if (slots.size() > 4) {
					SKSE::log::warn("planner: {} GetNeighbors slots found, hooking the first 4", slots.size());
					slots.resize(4);
				}
				for (std::size_t i = 0; i < slots.size(); ++i) {
					switch (i) {
					case 0: HookNeighbours<0>(slots[i]); break;
					case 1: HookNeighbours<1>(slots[i]); break;
					case 2: HookNeighbours<2>(slots[i]); break;
					default: HookNeighbours<3>(slots[i]); break;
					}
				}
				g_reverseWanted = true;
				return std::format("installed ({} vtable slot{})", slots.size(), slots.size() == 1 ? "" : "s");
			}

			// The planner's own location functions (30640, 90351, 90350, 90366), checked once and bound. The hook uses them, and so
			// does `dr door-info` (ResolveLocation below), even with bPlannerHook = 0.
			bool BindLocationFunctions()
			{
				static std::optional<bool> bound;
				if (bound) {
					return *bound;
				}
				bound = PrologueMatches(kBuildLocation, { 0x48, 0x89, 0x54, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40 }, "build location") &&
				        PrologueMatches(kAssignLocation, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x02 }, "assign location") &&
				        PrologueMatches(kDestroyLocation, { 0x48, 0x8B, 0x49, 0x20, 0x48, 0x85, 0xC9, 0x74 }, "destroy location") &&
				        PrologueMatches(kLocationValid, { 0x48, 0x8B, 0x15, -1, -1, -1, -1, 0x48, 0x83, 0xC2, 0x08, 0xE9 }, "location valid");
				if (*bound) {
					g_build = REL::Relocation<BuildFn>{ REL::ID(kBuildLocation) };
					g_assign = REL::Relocation<AssignFn>{ REL::ID(kAssignLocation) };
					g_destroy = REL::Relocation<DestroyFn>{ REL::ID(kDestroyLocation) };
					g_valid = REL::Relocation<ValidFn>{ REL::ID(kLocationValid) };
					g_pathing = REL::Relocation<std::uintptr_t>{ REL::ID(kPathingPointer) };
				}
				return *bound;
			}

			// "installed", or why not.
			std::string Install()
			{
				if (!Game::PlannerHookWanted()) {
					return "off (bPlannerHook=0)";
				}
				const auto original = Address(kBackwardLocation);
				if (!PrologueMatches(kBackwardLocation, { 0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 }, "PathingDoor backward location") ||
					!BindLocationFunctions()) {
					return "NOT installed (a planner function doesn't match 1.6.1170 / 1.7.104)";
				}
				REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_PathingDoor[0] };
				const auto                      current = reinterpret_cast<const std::uintptr_t*>(vtable.address())[kSlot];
				const auto                      text = REL::Module::get().segment(REL::Segment::textx);
				const bool                      inGame = current >= text.address() && current < text.address() + text.size();
				if (current != original && inGame) {
					SKSE::log::error("planner: PathingDoor vtable slot {:X} holds {:X}, expected {:X} (ID {})", kSlot, current, original, kBackwardLocation);
					return "NOT installed (the PathingDoor vtable slot isn't 30821)";
				}
				if (current != original) {
					SKSE::log::info("planner: PathingDoor slot {:X} is already hooked by another mod; chaining", kSlot);
				}
				BackwardLocation::func = vtable.write_vfunc(kSlot, BackwardLocation::thunk);
				if (!Game::PlannerReverseWanted()) {
					return "installed; reverse searches off (bPlannerReverse=0)";
				}
				return "installed; reverse searches " + InstallReverse();
			}
		}

		template <class Hook>
		void WriteCall(std::uintptr_t a_site)
		{
			Hook::func = SKSE::GetTrampoline().write_call<5>(a_site, Hook::thunk);
		}

		// ---------------------------------------------------------------------------------------------
		// Ghost door logging (0.5, bTrace only, no behaviour change). Every door animation goes through SetOpenState:
		//   14284  (TESObjectREFR* door, TESObjectREFR* activator)  RVA 0x1D9590: toggles on activation
		//   14287  (TESObjectREFR* ref, bool open, bool snap)       RVA 0x1D9EB0: BGSOpenCloseForm::SetOpenState
		// (the only callers of PlayAnimation 14297). Both are called directly from the sites below, so each site gets a
		// call-through thunk; it logs when the door is the vanilla linked partner of a door with a redirected NPC use in the
		// last 5 s, then calls the original unchanged. rax is passed through (the return type isn't used by any caller).
		namespace Ghost
		{
			constexpr std::uint64_t kActivate = 14284;
			constexpr std::uint64_t kSetState = 14287;

			struct Site
			{
				std::uint64_t id;
				std::uintptr_t offset;
			};
			constexpr std::array<Site, 5> kActivateSites{ {
				{ 17702, 0x184 }, { 17887, 0x21C }, { 17922, 0x3A0 }, { 17926, 0x38 }, { 51125, 0x80 },
			} };
			constexpr std::array<Site, 8> kSetStateSites{ {
				{ 19286, 0x31D }, { 19531, 0x16B }, { 19532, 0x1D7 }, { 19757, 0xDA }, { 22261, 0x7B }, { 22335, 0x100 }, { 36991, 0x116D }, { 56198, 0x2F },
			} };

			// The vanilla partner of a redirected door that had an NPC use <5 s ago.
			void Log(RE::TESObjectREFR* a_door, std::string_view a_what, std::uintptr_t a_caller)
			{
				if (!a_door || !Game::Trace()) {
					return;
				}
				if (const auto source = g_recentPartners.Recent(a_door->GetFormID(), std::chrono::steady_clock::now(), kGhostWindow)) {
					SKSE::log::info("ghost door: {} is the vanilla partner of redirected door {:08X} (NPC use in the last 5 s); {}; caller RVA 0x{:X}",
						Game::Name(a_door), *source, a_what, a_caller);
				}
			}

			std::uintptr_t Caller(void* a_returnAddress)
			{
				return reinterpret_cast<std::uintptr_t>(a_returnAddress) - REL::Module::get().base();
			}

			template <int N>
			struct Activate
			{
				static std::uint64_t thunk(RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_activator)
				{
					const auto caller = Caller(_ReturnAddress());
					Log(a_door, std::format("SetOpenState 14284 (toggle on activation) by {}", Game::Name(a_activator)), caller);
					return func(a_door, a_activator);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			template <int N>
			struct SetState
			{
				static std::uint64_t thunk(RE::TESObjectREFR* a_ref, std::uint8_t a_open, std::uint8_t a_snap)
				{
					const auto caller = Caller(_ReturnAddress());
					Log(a_ref, std::format("SetOpenState 14287 new state {}{}", a_open ? "open" : "closed", a_snap ? " (snap)" : ""), caller);
					return func(a_ref, a_open, a_snap);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			template <std::size_t I>
			bool InstallSite()
			{
				if constexpr (I < kActivateSites.size()) {
					constexpr auto site = kActivateSites[I];
					const auto     address = Address(site.id) + site.offset;
					if (!CheckCall(address, Address(kActivate), std::format("ghost: SetOpenState 14284 caller ({}+0x{:X})", site.id, site.offset))) {
						return false;
					}
					WriteCall<Activate<static_cast<int>(I)>>(address);
				} else {
					constexpr auto site = kSetStateSites[I - kActivateSites.size()];
					const auto     address = Address(site.id) + site.offset;
					if (!CheckCall(address, Address(kSetState), std::format("ghost: SetOpenState 14287 caller ({}+0x{:X})", site.id, site.offset))) {
						return false;
					}
					WriteCall<SetState<static_cast<int>(I)>>(address);
				}
				return true;
			}

			template <std::size_t... I>
			std::size_t InstallAll(std::index_sequence<I...>)
			{
				return (static_cast<std::size_t>(InstallSite<I>()) + ...);
			}

			// The callee prologues too (a call-through thunk is only right for these two functions).
			std::string Install()
			{
				constexpr std::uint8_t kActivatePrologue[] = { 0x48, 0x85, 0xC9, 0x0F, 0x84 };                                // test rcx,rcx / je
				constexpr std::uint8_t kSetStatePrologue[] = { 0x40, 0x53, 0x56, 0x41, 0x54, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x38 };  // push rbx/rsi/r12/r15; sub rsp,38h
				if (std::memcmp(reinterpret_cast<const void*>(Address(kActivate)), kActivatePrologue, sizeof(kActivatePrologue)) != 0 ||
					std::memcmp(reinterpret_cast<const void*>(Address(kSetState)), kSetStatePrologue, sizeof(kSetStatePrologue)) != 0) {
					SKSE::log::error("ghost: SetOpenState 14284/14287 don't match the 1.6.1170 / 1.7.104 prologues");
					return "NOT installed (SetOpenState doesn't match 1.6.1170 / 1.7.104)";
				}
				constexpr auto total = kActivateSites.size() + kSetStateSites.size();
				const auto     installed = InstallAll(std::make_index_sequence<total>{});
				return std::format("{} of {} call sites hooked", installed, total);
			}
		}

		bool InstallPlayer()
		{
			const auto queueSite = Address(kDoPlayerTeleport) + 0x1B1;
			const auto snapSite = Address(kDoorArrival) + 0x74;
			if (!CheckCall(queueSite, Address(kQueueTargetLoc), "player: queue move (17924+0x1B1)") ||
				!CheckCall(snapSite, Address(kNavmeshSnap), "player: arrival snap (17927+0x74)")) {
				return false;
			}
			g_vanillaArrival = REL::Relocation<void(std::int64_t)>{ REL::ID(kDoorArrival) };
			WriteCall<QueuePlayerMove>(queueSite);
			WriteCall<NavmeshSnap<0>>(snapSite);
			return true;
		}

		bool InstallNpcs()
		{
			const auto base = Address(kDoorActivate);
			struct Site
			{
				std::uintptr_t   offset;
				std::uint64_t    target;
				std::string_view what;
			};
			constexpr std::array<Site, 6> sites{ {
				{ 0x545, kTeleportCell, "npc: cell (17922+0x545)" },
				{ 0x550, kTeleportWorld, "npc: world (17922+0x550)" },
				{ 0x568, kTeleportPosition, "npc: position (17922+0x568)" },
				{ 0x590, kTeleportRotation, "npc: rotation (17922+0x590)" },
				{ 0x5AD, kNavmeshSnap, "npc: snap (17922+0x5AD)" },
				{ 0x5DD, kTeleportRotation, "npc: rotation (17922+0x5DD)" },
			} };
			for (const auto& site : sites) {
				if (!CheckCall(base + site.offset, Address(site.target), site.what)) {
					return false;
				}
			}
			WriteCall<NpcCell>(base + 0x545);
			WriteCall<NpcWorld>(base + 0x550);
			WriteCall<NpcPosition>(base + 0x568);
			WriteCall<NpcRotation<0>>(base + 0x590);
			WriteCall<NavmeshSnap<1>>(base + 0x5AD);
			WriteCall<NpcRotation<1>>(base + 0x5DD);
			REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_TESObjectDOOR[0] };
			DoorActivate::func = vtable.write_vfunc(0x37, DoorActivate::thunk);
			return true;
		}
	}

	LocationInfo ResolveLocation(const RE::NiPoint3& a_position, RE::TESObjectCELL* a_interior, RE::TESWorldSpace* a_world)
	{
		LocationInfo info;
		if (!Planner::BindLocationFunctions() || (!a_interior && !a_world) || !PlannerGuard::PositionOk(a_position.x, a_position.y, a_position.z)) {
			return info;
		}
		auto* pathing = *reinterpret_cast<void**>(Planner::g_pathing.address());
		if (!pathing) {
			return info;
		}
		info.available = true;
		// The same calls the planner makes for a far side (Planner::Redirect): build the location, ask whether it is usable.
		alignas(8) std::byte storage[sizeof(RE::BSPathingLocation)]{};
		auto*                temp = reinterpret_cast<RE::BSPathingLocation*>(storage);
		Planner::g_build(pathing, temp, &a_position, a_interior, a_interior ? nullptr : a_world);
		info.usable = Planner::g_valid(temp);
		if (info.usable && temp->navMeshInfo) {
			// 90366 (via 90367) stores the navmesh info at +0x10 and the triangle at +0x28 (0xFFFF = none).
			info.navmesh = temp->navMeshInfo->navMeshID;
			info.triangle = temp->triangle;
		}
		Planner::g_destroy(temp);
		return info;
	}

	void Install()
	{
		SKSE::AllocTrampoline(14 * 26);  // 8 call sites + 13 ghost-door sites here + the console hook (Console::InstallHook), which never allocates its own
		if (!REL::Module::IsAE()) {
			SKSE::log::error("DoorRedirect supports Skyrim AE 1.6.1170 and 1.7.104 only; doors stay vanilla");
			return;
		}
		const bool player = InstallPlayer();
		const bool npcs = InstallNpcs();
		SKSE::log::info("Hooks: player {}, NPCs {}", player ? "installed" : "NOT installed (doors stay vanilla for the player)",
			npcs ? "installed" : "NOT installed (doors stay vanilla for NPCs)");
		// Followers and the mount need no hook: 40656/40661 -> 41346 -> 37648 read the JAIL marker's teleport data (they place
		// followers when the player is sent to or released from jail, never for a door use); on a door use the followers are
		// placed by the snap (37438) we already replace. See PATHING_SPEC.md section 3 and the README.
		SKSE::log::info("Hooks: NPC route planner {}", Planner::Install());
		if (Game::TraceWantedAtLoad()) {
			SKSE::log::info("Hooks: ghost-door logging (bTrace): {}", Ghost::Install());
		}
	}
}
