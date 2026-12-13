#include "Game.h"

#include "Risk.h"

#include "Crc32.h"
#include "ExteriorGrid.h"
#include "Facing.h"
#include "NavmeshFile.h"
#include "PatchFile.h"
#include "PlannerGuard.h"

#include <thread>

namespace Game
{
	// 0.8 Door-Navmesh (docs/research/navmesh-lookup.md). Shared (by key: navmesh, triangle, winner) between the entries that name
	// the same triangle, and kept for the session. The immutable rule snapshot points at it; the AI threads read `state` (acquire)
	// and then the result, which the main thread wrote before storing `state` (release).
	struct NavTarget
	{
		std::string   label;      // the first entry that asked for it, for the log
		RE::FormID    meshId{ 0 };
		std::string   meshText;   // "0x7A2B1~Skyrim.esm" as written
		std::uint32_t triangle{ 0 };
		std::string   winner;
		// From the navigation data (NAVI), set at creation and never changed:
		RE::TESObjectCELL* interior{ nullptr };  // the navmesh's cell when it is an interior
		RE::TESWorldSpace* world{ nullptr };     // else the worldspace and the grid cell
		std::int16_t       gridX{ 0 }, gridY{ 0 };
		RE::NiPoint3       approx;
		// The result: 0 waiting for the cell, 1 resolved, 2 failed.
		std::atomic<int>     state{ 0 };
		std::array<float, 3> centroid{};
		std::string          reason;  // failed
		std::atomic<bool>    doorLogged{ false };  // "not resolved yet; the door works normally for NPCs" is logged once
		// 0.9: the triangle is read from the winner plugin's file at start (NavmeshFile, skqe) instead of waiting for the cell. Main
		// thread only (the worker gets copies and hands its answer back as a task).
		std::string           owner;           // the plugin that defines the navmesh form ("" for an editor-ID navmesh: no file read)
		std::uint32_t         localId{ 0 };    // its form ID inside `owner` (low 12 bits for an ESL)
		std::filesystem::path winnerPath;      // Data\<winner>, absolute
		int                   fileState{ 0 };  // 0 not asked, 1 being read, 2 done (answer applied), 3 the read failed (the cell-load path stays the way)
		bool                  fromFile{ false };  // `centroid` came from the file
		bool                  verified{ false };  // the loaded navmesh was seen and agrees (the winner is its last file); set once its cell has loaded
		double                fileMilliseconds{ 0.0 };
	};

	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;

		struct Settings
		{
			bool trace{ false };
			bool iniEditing{ false };     // bEnableEditing as read from the INI (game start, `dr reload`)
			bool forcedEditing{ false };  // `dr enable-editing`: on until the game ends or `dr disable-editing`
		};
		Settings g_settings;

		// The part of an entry that can still change after the snapshot is published: an entry whose destination names an
		// exterior cell that did not exist yet when the rules were read (exterior cells are created when their area loads).
		// It waits as "pending". Once the cell exists, interior or world is stored here (release); readers on any thread
		// load them (acquire). The snapshot itself is never modified, so no lock is needed.
		struct Pending
		{
			RE::FormID                      cellId{ 0 };  // runtime form ID of the destination cell, worked out once at load
			RE::FormID                      doorId{ 0 };
			std::string                     label;     // the rule's label, for the log
			std::string                     cellText;  // "0x9731~Skyrim.esm", for the log
			std::atomic<RE::TESObjectCELL*> interior{ nullptr };
			std::atomic<RE::TESWorldSpace*> world{ nullptr };
			std::atomic<bool>               doorLogged{ false };  // "not loaded yet; door works normally" is logged once
		};

		// One active entry per door (the first valid one wins), with its resolved destination.
		struct Active
		{
			std::shared_ptr<const Rules::Rule> rule;
			RE::TESObjectCELL*                 interior{ nullptr };
			RE::TESWorldSpace*                 world{ nullptr };
			std::shared_ptr<Pending>           pending;  // set while the destination cell was not loaded at load time
			std::shared_ptr<NavTarget>         nav;      // 0.8 Door-Navmesh: the triangle destination (no cell, world or position in the rule)
		};

		constexpr int kNavPending = 0;
		constexpr int kNavResolved = 1;
		constexpr int kNavFailed = 2;

		RE::TESObjectCELL* DestInterior(const Active& a_active)
		{
			if (a_active.nav) {  // known only once the triangle is: until then the entry behaves as if it had no destination
				return a_active.nav->state.load(std::memory_order_acquire) == kNavResolved ? a_active.nav->interior : nullptr;
			}
			return a_active.interior ? a_active.interior : (a_active.pending ? a_active.pending->interior.load(std::memory_order_acquire) : nullptr);
		}

		RE::TESWorldSpace* DestWorld(const Active& a_active)
		{
			if (a_active.nav) {
				return a_active.nav->state.load(std::memory_order_acquire) == kNavResolved ? a_active.nav->world : nullptr;
			}
			return a_active.world ? a_active.world : (a_active.pending ? a_active.pending->world.load(std::memory_order_acquire) : nullptr);
		}

		// Whether the entry has no destination yet (so the door works normally and the planner leaves it alone).
		bool IsPending(const Active& a_active)
		{
			if (a_active.nav) {
				return a_active.nav->state.load(std::memory_order_acquire) != kNavResolved;
			}
			return a_active.pending && !DestInterior(a_active) && !DestWorld(a_active);
		}

		// Where the entry sends someone: the rule's position, or a Door-Navmesh entry's triangle centroid once it is known (until then the
		// navmesh's approximate location, which only a player's stand-in move uses).
		RE::NiPoint3 PositionOf(const Active& a_active)
		{
			if (a_active.nav) {
				if (a_active.nav->state.load(std::memory_order_acquire) == kNavResolved) {
					return { a_active.nav->centroid[0], a_active.nav->centroid[1], a_active.nav->centroid[2] };
				}
				return a_active.nav->approx;
			}
			return { a_active.rule->position[0], a_active.rule->position[1], a_active.rule->position[2] };
		}

		// Tries to resolve a pending entry: a_cell if the caller has the cell at hand (the cell-loaded event), else a lookup
		// by form ID (a hash lookup under the form map's read lock, fine on any thread). True only for the call that
		// resolved it (it logs once).
		bool ResolvePending(Pending& a_pending, RE::TESObjectCELL* a_cell)
		{
			if (a_pending.interior.load(std::memory_order_acquire) || a_pending.world.load(std::memory_order_acquire)) {
				return false;
			}
			auto* cell = a_cell ? a_cell : RE::TESForm::LookupByID<RE::TESObjectCELL>(a_pending.cellId);
			if (!cell || cell->GetFormID() != a_pending.cellId) {
				return false;
			}
			bool        first = false;
			const char* kind = "interior";
			if (cell->IsInteriorCell()) {
				RE::TESObjectCELL* expected = nullptr;
				first = a_pending.interior.compare_exchange_strong(expected, cell, std::memory_order_acq_rel);
			} else if (auto* world = cell->GetRuntimeData().worldSpace) {
				RE::TESWorldSpace* expected = nullptr;
				first = a_pending.world.compare_exchange_strong(expected, world, std::memory_order_acq_rel);
				kind = "exterior";
			}
			if (first) {
				SKSE::log::info("{}: destination cell {} has loaded ({}, {}); the entry is active now", a_pending.label, a_pending.cellText, kind, Name(cell));
			}
			return first;
		}

		// One rule file as parsed (before conditions and forms are checked): kept in the snapshot so `dr reload <patch>` can
		// rebuild the rule set with the other files' entries unchanged.
		struct ParsedFile
		{
			std::string                                     fileName;  // "Foo_DOOR.ini" / "Foo.json"
			bool                                            ini{ false };
			std::string                                     patch;  // INI: the patch name (no suffix)
			std::vector<std::shared_ptr<const Rules::Rule>> rules;  // in file order
			std::vector<std::string>                        errors;  // entries that did not parse (each names file and line)
		};

		// What became of one entry (0.7): used, not used (reason), or beaten by an earlier entry for the same door.
		struct EntryStatus
		{
			std::shared_ptr<const Rules::Rule> rule;
			Checks::State                      state{ Checks::State::kActive };
			std::string                        reason;
			RE::FormID                         doorId{ 0 };
		};

		// Immutable once built; hooks (AI threads) take a shared_ptr to it under the lock and read it freely.
		struct RuleSet
		{
			std::unordered_map<RE::FormID, Active> byDoor;
			std::vector<ParsedFile>                files;  // JSON files first, then patch files, in precedence order
			std::vector<std::shared_ptr<Pending>>  pendings;  // entries still waiting for their exterior destination cell
			std::vector<std::shared_ptr<NavTarget>> navs;     // 0.8 Door-Navmesh targets of active entries that weren't resolved when the rules were built
			std::vector<EntryStatus>               statuses;  // what became of every entry whose condition held, in file order (0.7, `dr check`)
		};
		std::mutex                     g_setLock;
		std::shared_ptr<const RuleSet> g_set;

		std::shared_ptr<const RuleSet> Current()
		{
			const std::scoped_lock lock{ g_setLock };
			return g_set;
		}

		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() &&
			       std::ranges::equal(a_lhs, a_rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		std::string Lower(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		std::filesystem::path PluginsDir()
		{
			return std::filesystem::path("Data") / "SKSE" / "Plugins";
		}

		void ReadSettings()
		{
			const auto path = (PluginsDir() / "DoorRedirect.ini").string();
			g_settings.trace = GetPrivateProfileIntA("General", "bTrace", 0, path.c_str()) != 0;
			g_settings.iniEditing = GetPrivateProfileIntA("General", "bEnableEditing", 0, path.c_str()) != 0;
		}

		const RE::TESFile* LoadedPlugin(std::string_view a_name)
		{
			const auto* file = RE::TESDataHandler::GetSingleton()->LookupModByName(a_name);
			return file && file->compileIndex != 0xFF ? file : nullptr;
		}

		// The runtime form ID of "localId|plugin", or 0 if the plugin isn't loaded.
		RE::FormID RuntimeId(const Rules::FormRef& a_ref)
		{
			const auto* file = LoadedPlugin(a_ref.plugin);
			if (!file) {
				return 0;
			}
			const auto local = file->IsLight() ? (a_ref.localId & 0xFFF) : a_ref.localId;
			return RE::TESDataHandler::GetSingleton()->LookupFormID(local, a_ref.plugin);
		}

		// The pointers of every live form, built once per load: the editor-ID map keeps pointers to forms the game
		// discarded, so a form from it is only used if it is in here too (never dereference an unchecked one).
		struct LiveForms
		{
			bool                                  built{ false };
			std::unordered_set<const RE::TESForm*> forms;

			bool Contains(const RE::TESForm* a_form)
			{
				if (!built) {
					built = true;
					const auto& [map, lock] = RE::TESForm::GetAllForms();
					const RE::BSReadLockGuard guard{ lock };
					if (map) {
						for (const auto& [id, form] : *map) {
							if (form) {
								forms.insert(form);
							}
						}
					}
				}
				return forms.contains(a_form);
			}
		};

		// A form by editor ID and the plugin that defines it (po3's Tweaks fills the map; without it only a few types
		// have editor IDs).
		template <class T>
		T* FindByEditorId(std::string_view a_editorId, std::string_view a_plugin, LiveForms& a_live)
		{
			std::vector<RE::TESForm*> candidates;
			{
				const auto& [map, lock] = RE::TESForm::GetAllFormsByEditorID();
				const RE::BSReadLockGuard guard{ lock };
				if (!map) {
					return nullptr;
				}
				for (const auto& [key, form] : *map) {
					if (form && EqualsNoCase(key.c_str(), a_editorId)) {
						candidates.push_back(form);  // the pointer only; checked below
					}
				}
			}
			for (auto* form : candidates) {
				if (!a_live.Contains(form)) {
					continue;
				}
				const auto* file = form->GetFile(0);
				if (file && EqualsNoCase(file->GetFilename(), a_plugin)) {
					if (auto* typed = form->As<T>()) {
						return typed;
					}
				}
			}
			return nullptr;
		}

		template <class T>
		T* Resolve(const Rules::FormRef& a_ref, LiveForms& a_live)
		{
			if (!a_ref.IsEditorId()) {
				const auto id = RuntimeId(a_ref);
				return id ? RE::TESForm::LookupByID<T>(id) : nullptr;
			}
			if (!a_ref.plugin.empty()) {
				if (!LoadedPlugin(a_ref.plugin)) {
					return nullptr;
				}
				if constexpr (std::is_same_v<T, RE::TESWorldSpace>) {
					for (auto* world : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>()) {
						const auto* edid = world ? world->GetFormEditorID() : nullptr;
						const auto* file = world ? world->GetFile(0) : nullptr;
						if (edid && file && EqualsNoCase(edid, a_ref.editorId) && EqualsNoCase(file->GetFilename(), a_ref.plugin)) {
							return world;
						}
					}
				}
				if constexpr (std::is_same_v<T, RE::TESObjectCELL>) {
					for (auto* cell : RE::TESDataHandler::GetSingleton()->interiorCells) {
						const auto* edid = cell ? cell->GetFormEditorID() : nullptr;
						const auto* file = cell ? cell->GetFile(0) : nullptr;
						if (edid && file && EqualsNoCase(edid, a_ref.editorId) && EqualsNoCase(file->GetFilename(), a_ref.plugin)) {
							return cell;
						}
					}
				}
				return FindByEditorId<T>(a_ref.editorId, a_ref.plugin, a_live);
			}
			if constexpr (std::is_same_v<T, RE::TESWorldSpace>) {
				for (auto* world : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>()) {
					const auto* edid = world ? world->GetFormEditorID() : nullptr;
					if (edid && EqualsNoCase(edid, a_ref.editorId)) {
						return world;
					}
				}
				return nullptr;
			} else if constexpr (std::is_same_v<T, RE::TESObjectCELL>) {
				// Interior cells keep their editor IDs and are all in the data handler's list.
				for (auto* cell : RE::TESDataHandler::GetSingleton()->interiorCells) {
					const auto* edid = cell ? cell->GetFormEditorID() : nullptr;
					if (edid && EqualsNoCase(edid, a_ref.editorId)) {
						return cell;
					}
				}
				return RE::TESForm::LookupByEditorID<RE::TESObjectCELL>(a_ref.editorId);
			} else {
				return nullptr;
			}
		}

		// CRCs are computed once per plugin named in a crc(...) condition.
		std::map<std::string, std::optional<std::uint32_t>, std::less<>> g_crcCache;

		std::optional<std::uint32_t> PluginCrc(std::string_view a_name)
		{
			const auto key = Lower(a_name);
			if (const auto it = g_crcCache.find(key); it != g_crcCache.end()) {
				return it->second;
			}
			const auto started = std::chrono::steady_clock::now();
			auto       crc = Crc32::OfFile(std::filesystem::path("Data") / std::string(a_name));
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
			if (crc) {
				SKSE::log::info("CRC-32 of {} is {:08X} ({} ms)", a_name, *crc, ms);
			} else {
				SKSE::log::info("CRC-32 of {}: no such file in Data", a_name);
			}
			g_crcCache.emplace(key, crc);
			return crc;
		}

		Condition::Environment Environment()
		{
			Condition::Environment env;
			env.loaded = [](std::string_view a_name) { return LoadedPlugin(a_name) != nullptr; };
			env.crc = PluginCrc;
			return env;
		}

		// ---------------------------------------------------------------------------------------------
		// Exterior destination cells (docs/research/exterior-cell-lookup-1.7.104.md)

		// The engine's "get or load the exterior cell at this grid" (AE ID 20460, RVA 0x30D0E0), the one the `cow` command
		// and the player's moves use: TESObjectCELL* (TESWorldSpace*, int x, int y). It returns the cell if it exists; else
		// it asks each file of the worldspace for a CELL record at the grid (the file's OFST table, or a scan) and, only
		// when one has it, creates the cell form and loads the record. A grid with no record gives null and creates
		// nothing. It does not load references or 3D and does not attach the cell.
		using LoadExteriorCellFn = RE::TESObjectCELL*(RE::TESWorldSpace*, std::int32_t, std::int32_t);
		constexpr std::uint64_t kLoadExteriorCell = 20460;

		// The bracket the engine puts around such a load when the game is running (the `cow` command, MoveToExterior):
		// pauses the background cell/master-file loads while this thread loads one. Not used at kDataLoaded.
		class MasterFileLoadPause
		{
		public:
			MasterFileLoadPause()
			{
				if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->GetParentCell()) {
					if (auto* tes = RE::TES::GetSingleton()) {
						_tes = tes;
						_tes->CancelMasterFileLoads();
					}
				}
			}
			~MasterFileLoadPause()
			{
				if (_tes) {
					_tes->ResumeMasterFileLoads();
				}
			}
			MasterFileLoadPause(const MasterFileLoadPause&) = delete;
			MasterFileLoadPause& operator=(const MasterFileLoadPause&) = delete;

		private:
			RE::TES* _tes{ nullptr };
		};

		struct ExteriorFound
		{
			RE::TESObjectCELL* cell{ nullptr };
			RE::TESWorldSpace* world{ nullptr };
		};

		// Whether a worldspace is defined by the plugin or by one of its masters (the worldspace's own form, not an override).
		bool WorldDefinedBy(const RE::TESWorldSpace* a_world, const RE::TESFile* a_plugin)
		{
			const auto* owner = a_world->GetFile(0);
			if (!owner || !a_plugin) {
				return false;
			}
			if (owner == a_plugin) {
				return true;
			}
			for (std::uint32_t i = 0; a_plugin->masterPtrs && i < a_plugin->masterCount; ++i) {
				if (a_plugin->masterPtrs[i] == owner) {
					return true;
				}
			}
			return false;
		}

		// Finds the exterior cell a_cellId names at the entry's position (the grid is floor(pos / 4096)) by asking the engine
		// for the cell at that grid in each candidate worldspace: defined by the cell's plugin or one of its masters, with
		// bounds that contain the grid. A cell is accepted only when its form ID is a_cellId. Main thread only.
		ExteriorFound FindExteriorCell(const Rules::Rule& a_rule, RE::FormID a_cellId, const std::string& a_cellText, const std::string& a_label)
		{
			const auto started = std::chrono::steady_clock::now();
			const auto elapsed = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count(); };

			const auto gridX = ExteriorGrid::Index(a_rule.position[0]);
			const auto gridY = ExteriorGrid::Index(a_rule.position[1]);
			const auto* plugin = LoadedPlugin(a_rule.cell->plugin);
			if (!gridX || !gridY || !plugin) {
				SKSE::log::info("{}: destination cell {}: position ({:.1f}, {:.1f}) is not a usable exterior position; not looked up", a_label, a_cellText,
					a_rule.position[0], a_rule.position[1]);
				return {};
			}

			static REL::Relocation<LoadExteriorCellFn> load{ REL::ID(kLoadExteriorCell) };
			const MasterFileLoadPause                  pause;

			std::size_t tried = 0;
			for (auto* world : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>()) {
				if (!world || !WorldDefinedBy(world, plugin) ||
					!ExteriorGrid::BoundsContain(world->minimumCoords.x, world->minimumCoords.y, world->maximumCoords.x, world->maximumCoords.y, *gridX, *gridY)) {
					continue;
				}
				++tried;
				auto* cell = load(world, *gridX, *gridY);
				if (cell && cell->GetFormID() == a_cellId) {
					SKSE::log::info("{}: destination cell {} found by the engine's cell loader: {} grid ({}, {}), {} candidate worldspace(s) asked, {:.2f} ms; the entry is active from the start",
						a_label, a_cellText, Name(world), *gridX, *gridY, tried, elapsed());
					return { cell, world };
				}
			}
			SKSE::log::info("{}: destination cell {} is not at grid ({}, {}) in any of {} candidate worldspace(s) ({:.2f} ms); the entry waits for the cell to load (does its position lie inside that cell?)",
				a_label, a_cellText, *gridX, *gridY, tried, elapsed());
			return {};
		}

		// ---------------------------------------------------------------------------------------------
		// 0.8 Door-Navmesh (docs/research/navmesh-lookup.md)

		Summary InstallRules(std::vector<ParsedFile> a_files);

		// The navigation data the NAVI record fills at data load: TES::GetNavMeshInfoMap (AE ID 13403; it only constructs the map if
		// there is none, which can't be the case once the data has loaded) and, through the map, a navmesh's info by its form ID
		// (BSNavmeshInfoMap vfunc 2 = ID 30383: a hash lookup under the map's read lock). Same code on 1.6.1170 and 1.7.104.
		constexpr std::uint64_t kNavMeshInfoMapGetter = 13403;
		// PathingCell (the BSPathingCell subclass NAVI infos hold): +0x10 worldspace form ID (0 for an interior), +0x14 the interior cell's
		// form ID or, outdoors, the grid cell packed as (x << 16) | (y & 0xFFFF). Verified in PathingCell::Read/Resolve (IDs 30778,
		// 30784) on both versions; the vtable (ID 204305) is checked before the object is read.
		constexpr std::uint64_t kPathingCellVtable = 204305;
		struct PathingCellView
		{
			std::uintptr_t vtable;
			std::int32_t   refCount;
			std::int32_t   pad;
			std::uint32_t  world;
			std::uint32_t  cellOrGrid;
		};

		const RE::BSNavmeshInfo* NavInfoOf(RE::FormID a_meshId)
		{
			auto* tes = RE::TES::GetSingleton();
			if (!tes) {
				return nullptr;
			}
			using Fn = RE::NavMeshInfoMap*(RE::TES*);
			static REL::Relocation<Fn> getter{ REL::ID(kNavMeshInfoMapGetter) };
			auto*                      map = getter(tes);
			return map ? static_cast<RE::BSNavmeshInfoMap*>(map)->GetNavmeshInfo(a_meshId) : nullptr;
		}

		std::mutex                                                  g_navLock;  // main thread mostly; the console may ask too
		std::map<std::string, std::shared_ptr<NavTarget>, std::less<>> g_navTargets;

		std::string NavKey(RE::FormID a_meshId, std::uint32_t a_triangle, std::string_view a_winner)
		{
			return std::format("{:08X}:{}:{}", a_meshId, a_triangle, Lower(a_winner));
		}

		// The target for a Door-Navmesh entry (made once, from the navigation data); null with a_reason set when the entry can't be used.
		std::shared_ptr<NavTarget> NavTargetFor(const Rules::Rule& a_rule, const std::string& a_label, LiveForms& a_live, std::string& a_reason)
		{
			const auto& nav = *a_rule.navmesh;
			if (!LoadedPlugin(nav.mesh.plugin)) {
				a_reason = std::format("navmesh {}: plugin not loaded", nav.mesh.Describe());
				return nullptr;
			}
			if (!LoadedPlugin(nav.winner)) {
				a_reason = std::format("winner {}: plugin not loaded, so it can't be the winner of navmesh {}", nav.winner, nav.mesh.Describe());
				return nullptr;
			}
			RE::FormID meshId = 0;
			if (nav.mesh.IsEditorId()) {
				// Navmeshes have no editor IDs in the game's own data; one is only known while the navmesh is in memory (po3's Tweaks).
				if (const auto* mesh = FindByEditorId<RE::NavMesh>(nav.mesh.editorId, nav.mesh.plugin, a_live)) {
					meshId = mesh->GetFormID();
				} else {
					a_reason = std::format("navmesh {}: an editor ID is only known while the navmesh is loaded; write its form ID (0x<hex>~<plugin>) instead", nav.mesh.Describe());
					return nullptr;
				}
			} else {
				meshId = RuntimeId(nav.mesh);
			}
			if (!meshId) {
				a_reason = std::format("navmesh {}: plugin not loaded", nav.mesh.Describe());
				return nullptr;
			}
			const auto key = NavKey(meshId, nav.triangle, nav.winner);
			{
				const std::scoped_lock lock{ g_navLock };
				if (const auto it = g_navTargets.find(key); it != g_navTargets.end()) {
					return it->second;
				}
			}
			const auto* info = NavInfoOf(meshId);
			if (!info) {
				a_reason = std::format("navmesh {} isn't in the navigation data (NAVI) of this load order, so the game doesn't use it (is it the right form ID, and is its plugin the one that adds it?)", nav.mesh.Describe());
				return nullptr;
			}
			const auto* cell = info->pathingCell.get();
			if (!cell) {
				a_reason = std::format("navmesh {}: the navigation data has no cell for it", nav.mesh.Describe());
				return nullptr;
			}
			static REL::Relocation<std::uintptr_t> vtable{ REL::ID(kPathingCellVtable) };
			const auto*                            view = reinterpret_cast<const PathingCellView*>(cell);
			if (view->vtable != vtable.address()) {
				a_reason = std::format("navmesh {}: unexpected kind of pathing cell in the navigation data", nav.mesh.Describe());
				return nullptr;
			}
			auto target = std::make_shared<NavTarget>();
			target->label = a_label;
			target->meshId = meshId;
			target->meshText = nav.mesh.IsEditorId() ? nav.mesh.Describe() : std::format("0x{:X}~{}", nav.mesh.localId, nav.mesh.plugin);
			target->triangle = nav.triangle;
			target->winner = nav.winner;
			target->approx = info->approxLocation;
			if (!nav.mesh.IsEditorId()) {
				const auto* owner = LoadedPlugin(nav.mesh.plugin);
				target->owner = nav.mesh.plugin;
				target->localId = owner && owner->IsLight() ? (nav.mesh.localId & 0xFFF) : nav.mesh.localId;
				if (const auto* winnerFile = LoadedPlugin(nav.winner)) {
					target->winnerPath = std::filesystem::absolute(std::filesystem::path("Data") / std::string(winnerFile->GetFilename()));
				}
			}
			if (view->world == 0) {
				target->interior = RE::TESForm::LookupByID<RE::TESObjectCELL>(view->cellOrGrid);
				if (!target->interior || !target->interior->IsInteriorCell()) {
					a_reason = std::format("navmesh {}: its interior cell {:08X} isn't in memory", nav.mesh.Describe(), view->cellOrGrid);
					return nullptr;
				}
			} else {
				target->world = RE::TESForm::LookupByID<RE::TESWorldSpace>(view->world);
				if (!target->world) {
					a_reason = std::format("navmesh {}: its worldspace {:08X} isn't in memory", nav.mesh.Describe(), view->world);
					return nullptr;
				}
				target->gridX = static_cast<std::int16_t>(view->cellOrGrid >> 16);
				target->gridY = static_cast<std::int16_t>(view->cellOrGrid & 0xFFFF);
			}
			const std::scoped_lock lock{ g_navLock };
			return g_navTargets.emplace(key, std::move(target)).first->second;
		}

		// The navmesh's cell when it is in memory and attached (its navmeshes are then complete), else null.
		RE::TESObjectCELL* NavCellIfLoaded(const NavTarget& a_target)
		{
			RE::TESObjectCELL* cell = a_target.interior;
			if (!cell) {
				const RE::NiPoint3 middle{ (static_cast<float>(a_target.gridX) + 0.5f) * ExteriorGrid::kCellSize, (static_cast<float>(a_target.gridY) + 0.5f) * ExteriorGrid::kCellSize, 0.0f };
				cell = ExteriorCell(a_target.world, middle);
				if (cell == a_target.world->persistentCell) {
					return nullptr;  // no such exterior cell in memory
				}
			}
			return cell && cell->IsAttached() ? cell : nullptr;
		}

		bool IsCellOfTarget(const NavTarget& a_target, const RE::TESObjectCELL* a_cell)
		{
			if (!a_cell) {
				return false;
			}
			if (a_target.interior) {
				return a_cell == a_target.interior;
			}
			const auto* data = a_cell->IsInteriorCell() ? nullptr : a_cell->GetRuntimeData().cellData.exterior;
			return data && a_cell->GetRuntimeData().worldSpace == a_target.world && data->cellX == a_target.gridX && data->cellY == a_target.gridY;
		}

		void QueueRebuild()
		{
			static std::atomic<bool> queued{ false };
			if (queued.exchange(true)) {
				return;
			}
			SKSE::GetTaskInterface()->AddTask([] {
				queued.store(false);
				if (const auto set = Current()) {
					SKSE::log::info("Door-Navmesh: rebuilding the rules so the doors whose navmesh entry failed use their next entry");
					InstallRules(set->files);
				}
			});
		}

		NavResolution NavResult(const NavTarget& a_target)
		{
			NavResolution out;
			const auto    state = a_target.state.load(std::memory_order_acquire);
			if (state == kNavResolved) {
				out.state = NavResolution::State::kResolved;
				out.point = { a_target.centroid[0], a_target.centroid[1], a_target.centroid[2] };
			} else if (state == kNavFailed) {
				out.state = NavResolution::State::kFailed;
				out.reason = a_target.reason;
			}
			return out;
		}

		// Looks at the navmesh now if its cell is loaded (a_cell: the cell that has just finished loading, trusted as complete).
		// Main thread. a_queueRebuild: false when the caller is rebuilding the rules itself.
		// 0.9: a target already resolved from the plugin file (state resolved, not yet `verified`) is checked against the loaded navmesh:
		// its last source file must be the winner. The triangle then comes from the game's data only if the file didn't provide it.
		void TryResolveNav(NavTarget& a_target, RE::TESObjectCELL* a_cell, bool a_queueRebuild)
		{
			const auto before = a_target.state.load(std::memory_order_acquire);
			if (before == kNavFailed || (before == kNavResolved && a_target.verified)) {
				return;
			}
			RE::TESObjectCELL* cell = IsCellOfTarget(a_target, a_cell) ? a_cell : NavCellIfLoaded(a_target);
			if (!cell) {
				return;
			}
			auto fail = [&](std::string a_why) {
				a_target.reason = std::move(a_why);
				a_target.state.store(kNavFailed, std::memory_order_release);
				if (a_queueRebuild) {  // (InstallRules logs the reason itself)
					SKSE::log::warn("{}: {}; entry off", a_target.label, a_target.reason);
					QueueRebuild();
				}
			};
			const auto* meshes = cell->GetRuntimeData().navMeshes;
			const RE::NavMesh* mesh = nullptr;
			if (meshes) {
				for (const auto& candidate : meshes->navMeshes) {
					if (candidate && candidate->GetFormID() == a_target.meshId) {
						mesh = candidate.get();
						break;
					}
				}
			}
			if (!mesh) {
				return fail(std::format("navmesh {} is not among the navmeshes of its cell {} (which has loaded)", a_target.meshText, Name(cell)));
			}
			const auto* file = mesh->GetFile(-1);
			const std::string_view winnerNow = file ? file->GetFilename() : std::string_view{};
			if (!EqualsNoCase(winnerNow, a_target.winner)) {
				return fail(std::format("navmesh {} is overridden by {} (winner must be {}); its triangles may be renumbered", a_target.meshText,
					winnerNow.empty() ? "an unknown plugin" : std::string(winnerNow), a_target.winner));
			}
			const auto count = static_cast<std::uint32_t>(mesh->triangles.size());
			if (a_target.triangle >= count) {
				return fail(std::format("navmesh {} has {} triangles; triangle {} doesn't exist", a_target.meshText, count, a_target.triangle));
			}
			const auto& triangle = mesh->triangles[a_target.triangle];
			if (triangle.triangleFlags.any(RE::BSNavmeshTriangle::TriangleFlag::kDeleted)) {
				return fail(std::format("triangle {} of navmesh {} is deleted", a_target.triangle, a_target.meshText));
			}
			const auto vertexCount = mesh->vertices.size();
			if (triangle.vertices[0] >= vertexCount || triangle.vertices[1] >= vertexCount || triangle.vertices[2] >= vertexCount) {
				return fail(std::format("triangle {} of navmesh {} refers to a vertex that doesn't exist", a_target.triangle, a_target.meshText));
			}
			const auto& a = mesh->vertices[triangle.vertices[0]].location;
			const auto& b = mesh->vertices[triangle.vertices[1]].location;
			const auto& c = mesh->vertices[triangle.vertices[2]].location;
			const std::array<float, 3> loaded{ (a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f, (a.z + b.z + c.z) / 3.0f };
			if (before == kNavResolved) {
				// Read from the plugin file earlier: the loaded navmesh agrees on the winner and has the triangle. The centroids should be equal.
				const auto off = std::max({ std::abs(loaded[0] - a_target.centroid[0]), std::abs(loaded[1] - a_target.centroid[1]), std::abs(loaded[2] - a_target.centroid[2]) });
				a_target.verified = true;
				if (off > 1.0f) {
					SKSE::log::warn("{}: navmesh {} triangle {}: the loaded navmesh puts the centroid at ({:.1f}, {:.1f}, {:.1f}), {:.1f} units from the one read from {}; the file's point is kept (check the plugin and the load order)",
						a_target.label, a_target.meshText, a_target.triangle, loaded[0], loaded[1], loaded[2], off, a_target.winner);
				} else {
					SKSE::log::info("{}: navmesh {} triangle {}: its cell {} has loaded; the winner is {} as required and the triangle matches what was read from the file", a_target.label,
						a_target.meshText, a_target.triangle, Name(cell), winnerNow);
				}
				return;
			}
			a_target.centroid = loaded;
			a_target.fromFile = false;
			a_target.verified = true;
			a_target.state.store(kNavResolved, std::memory_order_release);
			SKSE::log::info("{}: navmesh {} triangle {} (winner {}, as required) is at ({:.1f}, {:.1f}, {:.1f}) in {}; the entry is active now", a_target.label, a_target.meshText,
				a_target.triangle, winnerNow, a_target.centroid[0], a_target.centroid[1], a_target.centroid[2], Name(cell));
		}

		// `dr reload` starts over for failed targets (the user may have fixed the load order's cause by then, or the data).
		void ForgetFailedNavTargets()
		{
			const std::scoped_lock lock{ g_navLock };
			std::erase_if(g_navTargets, [](const auto& item) { return item.second->state.load(std::memory_order_acquire) == kNavFailed; });
			// 0.9: a plugin file that could not be read is tried again too.
			for (const auto& [key, target] : g_navTargets) {
				if (target->fileState == 3) {
					target->fileState = 0;
				}
			}
		}

		struct RuleFile
		{
			std::filesystem::path path;
			bool                  ini{ false };
			std::string           patch;  // INI: the patch name (no suffix)
		};

		std::vector<RuleFile> RuleFiles()
		{
			std::vector<RuleFile> files;
			std::error_code       ec;
			{
				std::vector<std::filesystem::path> json;
				for (const auto& entry : std::filesystem::directory_iterator(PluginsDir() / "DoorRedirect", ec)) {
					if (entry.is_regular_file(ec) && Lower(entry.path().extension().string()) == ".json") {
						json.push_back(entry.path());
					}
				}
				// Alphabetical, so the order (and so "the first valid entry wins") is predictable.
				std::ranges::sort(json, [](const auto& a, const auto& b) { return PatchFile::Less(a.filename().string(), b.filename().string()); });
				for (auto& path : json) {
					files.push_back({ std::move(path), false, {} });
				}
			}
			{
				std::vector<std::pair<std::string, std::filesystem::path>> ini;  // patch name, path
				for (const auto& entry : std::filesystem::directory_iterator(PatchDir(), ec)) {
					const auto name = entry.path().filename().string();
					const auto suffix = PatchFile::kSuffix;
					if (entry.is_regular_file(ec) && name.size() > suffix.size() && EqualsNoCase(std::string_view(name).substr(name.size() - suffix.size()), suffix)) {
						ini.emplace_back(name.substr(0, name.size() - suffix.size()), entry.path());
					}
				}
				std::ranges::sort(ini, [](const auto& a, const auto& b) { return PatchFile::Less(a.first, b.first); });
				for (auto& [name, path] : ini) {
					files.push_back({ std::move(path), true, name });
				}
			}
			return files;
		}

		std::string ReadText(const std::filesystem::path& a_path)
		{
			std::ifstream in(a_path, std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}

		ParsedFile ReadFile(const RuleFile& a_file)
		{
			ParsedFile out;
			out.fileName = a_file.path.filename().string();
			out.ini = a_file.ini;
			out.patch = a_file.patch;
			auto result = a_file.ini ? PatchFile::Parse(ReadText(a_file.path), out.fileName) : Rules::ParseFile(ReadText(a_file.path), out.fileName);
			out.errors = std::move(result.errors);
			for (auto& rule : result.rules) {
				out.rules.push_back(std::make_shared<const Rules::Rule>(std::move(rule)));
			}
			return out;
		}

		bool Within(float a_value, float a_expected, float a_tolerance)
		{
			return std::fabs(a_value - a_expected) <= a_tolerance;
		}

		float Radians(float a_degrees)
		{
			return a_degrees * kPi / 180.0f;
		}

		float NorthRotationOf(RE::TESObjectCELL* a_interior, RE::TESWorldSpace* a_world)
		{
			if (a_interior) {
				return NorthRotation(a_interior);
			}
			return a_world ? a_world->northRotation : 0.0f;
		}

		// The door-state checks every use makes (deleted, below minZ, moved away from doorPosition): "" = the rule holds.
		std::string StateRefusal(const Rules::Rule& a_rule, RE::TESObjectREFR* a_door)
		{
			const auto pos = a_door->GetPosition();
			if (a_door->IsDeleted()) {
				return "door is deleted";
			}
			if (pos.z < a_rule.minZ) {
				return std::format("door z {:.1f} is below minZ {:.1f}", pos.z, a_rule.minZ);
			}
			if (a_rule.doorPosition) {
				const auto& want = *a_rule.doorPosition;
				if (!Within(pos.x, want[0], a_rule.tolerance) || !Within(pos.y, want[1], a_rule.tolerance) || !Within(pos.z, want[2], a_rule.tolerance)) {
					return std::format("door is at ({:.2f}, {:.2f}, {:.2f}), not within {} of ({:.2f}, {:.2f}, {:.2f})", pos.x, pos.y, pos.z,
						a_rule.tolerance, want[0], want[1], want[2]);
				}
			}
			return {};
		}

		// Whether a rule's `who` lets this user through (a_isPlayer false = an NPC; the planner has no actor and counts as one).
		bool WhoAllows(const Rules::Rule& a_rule, bool a_isPlayer)
		{
			return !(a_rule.who == Rules::Who::kPlayer && !a_isPlayer) && !(a_rule.who == Rules::Who::kNpcs && a_isPlayer);
		}
	}

	bool Trace()
	{
		return g_settings.trace;
	}

	bool EditingEnabled()
	{
		return g_settings.iniEditing || g_settings.forcedEditing;
	}

	bool EditingFromIni()
	{
		return g_settings.iniEditing;
	}

	void ForceEditing(bool a_on)
	{
		g_settings.forcedEditing = a_on;
	}

	void RefreshSettings()
	{
		ReadSettings();
	}

	std::filesystem::path PatchDir()
	{
		return std::filesystem::path("Data") / "DoorRedirect";
	}

	std::string Name(const RE::TESForm* a_form)
	{
		if (!a_form) {
			return "none";
		}
		const auto* edid = a_form->GetFormEditorID();
		return edid && *edid ? std::format("{:08X} {}", a_form->GetFormID(), edid) : std::format("{:08X}", a_form->GetFormID());
	}

	std::string FormToken(const RE::TESForm* a_form)
	{
		const auto* file = a_form ? a_form->GetFile(0) : nullptr;
		if (!file) {
			return {};
		}
		const RE::FormID local = a_form->GetFormID() & (file->IsLight() ? 0xFFFu : 0xFFFFFFu);
		return std::format("0x{:X}~{}", local, file->GetFilename());
	}

	std::string TokenOfFormId(RE::FormID a_id)
	{
		auto*      handler = RE::TESDataHandler::GetSingleton();
		const auto index = static_cast<std::uint8_t>(a_id >> 24);
		const RE::TESFile* file = nullptr;
		bool light = false;
		if (!handler) {
			return {};
		}
		if (index == 0xFE) {
			file = handler->LookupLoadedLightModByIndex(static_cast<std::uint16_t>((a_id >> 12) & 0xFFF));
			light = true;
		} else {
			file = handler->LookupLoadedModByIndex(index);
		}
		if (!file) {
			return {};
		}
		return std::format("0x{:X}~{}", a_id & (light ? 0xFFFu : 0xFFFFFFu), file->GetFilename());
	}

	std::string EditorId(const RE::TESForm* a_form)
	{
		if (!a_form) {
			return {};
		}
		if (const auto* own = a_form->GetFormEditorID(); own && *own) {
			return own;
		}
		const auto& [map, lock] = RE::TESForm::GetAllFormsByEditorID();
		const RE::BSReadLockGuard guard{ lock };
		if (map) {
			for (const auto& [key, form] : *map) {
				if (form == a_form) {  // pointer comparison only
					return key.c_str();
				}
			}
		}
		return {};
	}

	RE::TESObjectCELL* ExteriorCell(RE::TESWorldSpace* a_world, const RE::NiPoint3& a_position)
	{
		if (!a_world) {
			return nullptr;
		}
		const auto x = static_cast<std::int16_t>(std::floor(a_position.x / 4096.0f));
		const auto y = static_cast<std::int16_t>(std::floor(a_position.y / 4096.0f));
		if (const auto it = a_world->cellMap.find(RE::CellID(y, x)); it != a_world->cellMap.end() && it->second) {
			return it->second;
		}
		return a_world->persistentCell;
	}

	float NorthRotation(RE::TESObjectCELL* a_cell)
	{
		if (!a_cell) {
			return 0.0f;
		}
		if (a_cell->IsInteriorCell()) {
			const auto* north = a_cell->extraList.GetByType<RE::ExtraNorthRotation>();
			return north ? north->northRot : 0.0f;
		}
		const auto* world = a_cell->GetRuntimeData().worldSpace;
		return world ? world->northRotation : 0.0f;
	}

	namespace
	{
		// The planner's reverse search (from a goal inside an interior X) expands X's own exit door D_in, whose data still says
		// "outside, at the redirected door L". Not fixed in the engine (0.3); see README "Return doors". Options kept for
		// later: PathingDoor slot 0xF (ID 30825, the linked door's proxy, used when search+0x235 is set) and the lock filter
		// at search+0x228. Here: say so for each redirected door whose partner has no rule that applies to NPCs.
		void LogReturnDoor(const RuleSet& a_set, RE::FormID a_id, const Active& a_active)
		{
			if (a_active.rule->who == Rules::Who::kPlayer) {
				return;  // the planner never sees it
			}
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_id);
			const auto* extra = door ? door->extraList.GetByType<RE::ExtraTeleport>() : nullptr;
			if (!extra || !extra->teleportData || !extra->teleportData->linkedDoor) {
				return;
			}
			RE::NiPointer<RE::TESObjectREFR> partner;
			if (!RE::TESObjectREFR::LookupByHandle(extra->teleportData->linkedDoor.native_handle(), partner) || !partner) {
				if (g_settings.trace) {
					SKSE::log::info("door {:08X} redirected; its vanilla partner isn't in memory, so its return door can't be checked", a_id);
				}
				return;
			}
			if (const auto it = a_set.byDoor.find(partner->GetFormID()); it != a_set.byDoor.end() && it->second.rule->who != Rules::Who::kPlayer) {
				return;
			}
			const auto* cell = partner->GetParentCell();
			SKSE::log::info("door {} redirected; its vanilla partner {} (cell {}) still leads back to {}: NPC routes into {} may still plan through {} (see README \"Return doors\")",
				Name(door), Name(partner.get()), cell ? Name(cell) : "not loaded yet", Name(door), cell ? Name(cell) : "that cell", Name(door));
		}

		// Entries still waiting for their destination cell are skipped here: the planner ignores them, so there is no
		// route to warn about yet. The line is logged when the cell loads (see CellSink).
		void LogReturnDoors(const RuleSet& a_set)
		{
			for (const auto& [id, active] : a_set.byDoor) {
				if (!IsPending(active)) {
					LogReturnDoor(a_set, id, active);
				}
			}
		}
	}

	// ---- 0.9: Door-Navmesh triangles from the plugin file (docs/research/navmesh-from-plugin.md)
	namespace
	{
		// Main thread: the worker's answer for one target. Only a target still waiting for its cell takes it (the cell may have loaded
		// first, or the entry failed some other way).
		void ApplyNavFileResult(const std::shared_ptr<NavTarget>& a_target, const NavmeshFile::Result& a_result)
		{
			using Status = NavmeshFile::Status;
			a_target->fileMilliseconds = a_result.milliseconds;
			if (a_result.status == Status::kReadFailed) {
				a_target->fileState = 3;
				SKSE::log::warn("{}: navmesh {} triangle {}: not read from the plugin file ({}); the entry waits for its cell to load instead", a_target->label, a_target->meshText,
					a_target->triangle, a_result.reason);
				return;
			}
			a_target->fileState = 2;
			if (a_target->state.load(std::memory_order_acquire) != kNavPending) {
				return;  // its cell loaded first (resolved or failed), or an earlier answer failed it
			}
			if (a_result.status == Status::kOk) {
				a_target->centroid = a_result.centroid;
				a_target->fromFile = true;
				a_target->state.store(kNavResolved, std::memory_order_release);
				SKSE::log::info("{}: navmesh {} triangle {} (winner {}) is at ({:.1f}, {:.1f}, {:.1f}), read from the plugin file in {:.1f} ms; the entry is active now (the loaded navmesh confirms the winner once its cell has loaded)",
					a_target->label, a_target->meshText, a_target->triangle, a_target->winner, a_target->centroid[0], a_target->centroid[1], a_target->centroid[2], a_result.milliseconds);
				if (const auto set = Current()) {
					for (const auto& [doorId, active] : set->byDoor) {
						if (active.nav == a_target) {
							LogReturnDoor(*set, doorId, active);
						}
					}
				}
			} else {
				a_target->reason = std::format("navmesh {}: {}", a_target->meshText, a_result.reason);
				a_target->state.store(kNavFailed, std::memory_order_release);
				SKSE::log::warn("{}: {}; entry off", a_target->label, a_target->reason);
				QueueRebuild();
			}
		}

		// Reads, on one worker thread, the triangles of every Door-Navmesh target that hasn't been asked yet, one plugin file after the other
		// (each opened once). The worker touches no game data: it gets copies, and each plugin's answers come back as one task on the main
		// thread (ApplyNavFileResult). A failed read leaves the target waiting for its cell (the 0.8 way).
		void StartNavFileReads()
		{
			struct Group
			{
				std::filesystem::path                   path;
				std::string                             winner;
				std::vector<NavmeshFile::Request>       requests;
				std::vector<std::shared_ptr<NavTarget>> targets;
			};
			std::vector<Group> groups;
			{
				const std::scoped_lock lock{ g_navLock };
				for (const auto& [key, target] : g_navTargets) {
					if (target->fileState != 0 || target->state.load(std::memory_order_acquire) != kNavPending || target->owner.empty() || target->winnerPath.empty()) {
						continue;
					}
					target->fileState = 1;
					auto it = std::ranges::find_if(groups, [&](const Group& g) { return g.path == target->winnerPath; });
					if (it == groups.end()) {
						groups.push_back({ target->winnerPath, target->winner, {}, {} });
						it = std::prev(groups.end());
					}
					it->requests.push_back({ target->owner, target->localId, target->triangle });
					it->targets.push_back(target);
				}
			}
			if (groups.empty()) {
				return;
			}
			std::size_t count = 0;
			for (const auto& g : groups) {
				count += g.targets.size();
			}
			SKSE::log::info("Door-Navmesh: reading {} triangle(s) from {} plugin file(s) on a worker thread; entries stay on the cell-load path until each answer arrives", count, groups.size());
			std::thread([groups = std::move(groups)]() mutable {
				const auto started = std::chrono::steady_clock::now();
				for (auto& group : groups) {
					NavmeshFile::Report report;
					try {
						report = NavmeshFile::Read(group.path, group.requests);
					} catch (const std::exception& e) {
						report.error = e.what();
						report.results.assign(group.requests.size(), NavmeshFile::Result{ NavmeshFile::Status::kReadFailed, std::string("exception: ") + e.what(), {}, 0, 0, 0.0 });
					} catch (...) {
						report.error = "unknown exception";
						report.results.assign(group.requests.size(), NavmeshFile::Result{ NavmeshFile::Status::kReadFailed, "unknown exception", {}, 0, 0, 0.0 });
					}
					SKSE::log::info("Door-Navmesh: {}: {} triangle(s) read in {:.1f} ms (opening the plugin {:.1f} ms){}", group.winner, group.requests.size(), report.totalMilliseconds,
						report.openMilliseconds, report.error.empty() ? "" : "; ERROR: " + report.error);
					SKSE::GetTaskInterface()->AddTask([targets = std::move(group.targets), results = std::move(report.results)] {
						for (std::size_t i = 0; i < targets.size() && i < results.size(); ++i) {
							ApplyNavFileResult(targets[i], results[i]);
						}
					});
				}
				SKSE::log::info("Door-Navmesh: all plugin files read in {:.1f} ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
			}).detach();
		}
	}

	namespace
	{
		// Checks every parsed entry (conditions, forms) and builds the rule set from them: for each door the first valid
		// entry, in file order, wins. Logs a summary and swaps the snapshot in.
		Summary InstallRules(std::vector<ParsedFile> a_files)
		{
			ReadSettings();
			auto       set = std::make_shared<RuleSet>();
			const auto env = Environment();
			LiveForms  live;
			Summary    summary;

			for (const auto& file : a_files) {
				++summary.files;
				for (const auto& rule : file.rules) {
					++summary.entries;
					const auto  label = rule->Label();
					std::string reason;

					if (!rule->when.Evaluate(env)) {
						SKSE::log::info("{}: condition is false, entry off: {}", label, rule->whenText);
						++summary.skipped;
						continue;
					}

					// The door reference.
					RE::TESObjectREFR* door = nullptr;
					RE::FormID         doorId = 0;
					if (rule->door.IsEditorId()) {
						if (!LoadedPlugin(rule->door.plugin)) {
							reason = std::format("door {}: plugin not loaded", rule->door.Describe());
						} else if ((door = Resolve<RE::TESObjectREFR>(rule->door, live)) == nullptr) {
							reason = std::format("door {}: no reference with that editor ID in that plugin (reference editor IDs need po3's Tweaks)", rule->door.Describe());
						} else {
							doorId = door->GetFormID();
						}
					} else {
						doorId = RuntimeId(rule->door);
						if (!doorId) {
							reason = std::format("door {}: plugin not loaded", rule->door.Describe());
						} else {
							door = RE::TESForm::LookupByID<RE::TESObjectREFR>(doorId);
						}
					}

					// The destination.
					Active entry;
					entry.rule = rule;
					if (reason.empty() && rule->navmesh) {
						// 0.8: the destination is a navmesh triangle. Cell or worldspace come from the navigation data; the point and the
						// winner check need the navmesh's data (its cell loaded): resolved now if it is, else when it loads.
						entry.nav = NavTargetFor(*rule, label, live, reason);
						if (entry.nav) {
							TryResolveNav(*entry.nav, nullptr, false);
							if (entry.nav->state.load(std::memory_order_acquire) == kNavFailed) {
								reason = entry.nav->reason;
								entry.nav.reset();
							}
						}
					} else if (reason.empty() && rule->cell) {
						auto* cell = Resolve<RE::TESObjectCELL>(*rule->cell, live);
						if (!cell && rule->cellMayBeExterior) {
							// A patch file's destination may also name a worldspace (the position picks the cell). Worldspaces
							// always exist at this point; exterior cells only once their area has loaded.
							entry.world = Resolve<RE::TESWorldSpace>(*rule->cell, live);
							if (!entry.world && !rule->cell->IsEditorId()) {
								if (const auto cellId = RuntimeId(*rule->cell)) {
									const auto cellText = std::format("0x{:X}~{}", rule->cell->localId, rule->cell->plugin);
									// Ask the engine for the exterior cell now (same as the game does on the first visit), so the
									// entry works from the first use. Not found: wait for the cell to load, as before.
									if (const auto found = FindExteriorCell(*rule, cellId, cellText, label); found.cell) {
										entry.world = found.world;
									} else {
										entry.pending = std::make_shared<Pending>();
										entry.pending->cellId = cellId;
										entry.pending->doorId = doorId;
										entry.pending->label = label;
										entry.pending->cellText = cellText;
									}
								}
							}
						}
						if (!cell && !entry.world && !entry.pending) {
							reason = std::format("destination {} not found", rule->cell->Describe());
						} else if (!cell) {
							// a worldspace, or a pending exterior cell: nothing more to check
						} else if (cell->IsInteriorCell()) {
							entry.interior = cell;
						} else if (rule->cellMayBeExterior) {
							entry.world = cell->GetRuntimeData().worldSpace;
							if (!entry.world) {
								reason = std::format("destination cell {} is an exterior cell with no worldspace", rule->cell->Describe());
							}
						} else {
							reason = std::format("destination cell {} is an exterior cell; use \"world\" and a position instead", rule->cell->Describe());
						}
					} else if (reason.empty() && rule->world) {
						entry.world = Resolve<RE::TESWorldSpace>(*rule->world, live);
						if (!entry.world) {
							reason = std::format("destination worldspace {} not found", rule->world->Describe());
						}
					}

					// The door itself. Load doors are usually persistent, so the form exists now; one in a cell that isn't loaded
					// yet can't be checked, so it is accepted and checked when used.
					if (reason.empty()) {
						if (!door) {
							SKSE::log::info("{}: door {:08X} is not in memory now (its cell isn't loaded); accepted, checked when used", label, doorId);
						} else {
							const auto* base = door->GetBaseObject();
							if (!base || !base->Is(RE::FormType::Door)) {
								reason = std::format("{:08X} is not a door reference", doorId);
							} else if (!door->extraList.HasType(RE::ExtraDataType::kTeleport)) {
								reason = std::format("door {:08X} is not a load door (no teleport)", doorId);
							}
						}
					}
					if (!reason.empty()) {
						SKSE::log::warn("{}: {}; entry off", label, reason);
						set->statuses.push_back({ rule, Checks::State::kInvalid, reason, doorId });
						++summary.skipped;
						continue;
					}
					if (const auto it = set->byDoor.find(doorId); it != set->byDoor.end()) {
						SKSE::log::info("{}: door {:08X} already uses {} (the first valid entry wins); entry unused", label, doorId, it->second.rule->Label());
						set->statuses.push_back({ rule, Checks::State::kShadowed, {}, doorId });
						++summary.skipped;
						continue;
					}
					set->statuses.push_back({ rule, Checks::State::kActive, {}, doorId });
					std::string destName;
					if (entry.nav) {
						if (entry.nav->state.load(std::memory_order_acquire) == kNavResolved) {
							destName = std::format("navmesh {} triangle {}: {}", entry.nav->meshText, entry.nav->triangle, entry.nav->interior ? Name(entry.nav->interior) : Name(entry.nav->world));
							if (!entry.nav->verified) {
								set->navs.push_back(entry.nav);  // read from the plugin file: the loaded navmesh still has to confirm the winner
							}
						} else {
							SKSE::log::info("{}: navmesh {} triangle {} (winner {}): its cell {} hasn't loaded yet, so the winner and the triangle can't be checked; the entry waits for the plugin file's answer or the cell", label,
								entry.nav->meshText, entry.nav->triangle, entry.nav->winner,
								entry.nav->interior ? Name(entry.nav->interior) : std::format("({}, {}) of {}", entry.nav->gridX, entry.nav->gridY, Name(entry.nav->world)));
							destName = std::format("navmesh {} triangle {} (waiting for its cell to load)", entry.nav->meshText, entry.nav->triangle);
							set->navs.push_back(entry.nav);
						}
					} else if (entry.pending) {
						SKSE::log::info("{}: destination cell {} not loaded yet (exterior cells exist only once their area has loaded); the entry waits for it", label,
							entry.pending->cellText);
						destName = std::format("cell {} (waiting for it to load)", entry.pending->cellText);
						set->pendings.push_back(entry.pending);
					} else {
						destName = entry.interior ? Name(entry.interior) : Name(entry.world);
					}
					const auto shown = PositionOf(entry);
					SKSE::log::info("{}: door {:08X} -> {} ({:.1f}, {:.1f}, {:.1f}), placement {}, who {}", label, doorId, destName,
						shown.x, shown.y, shown.z, Rules::Name(rule->placement), Rules::Name(rule->who));
					set->byDoor.emplace(doorId, std::move(entry));
				}
		}
		summary.doors = set->byDoor.size();
		LogReturnDoors(*set);
		SKSE::log::info("Rules: {} file(s), {} entr(ies) read, {} door(s) redirected ({} waiting for their cell to load), {} entr(ies) not used; trace {}", summary.files,
			summary.entries, summary.doors, set->pendings.size() + set->navs.size(), summary.skipped, g_settings.trace ? "on" : "off");
		set->files = std::move(a_files);
		{
			const std::scoped_lock lock{ g_setLock };
			g_set = std::move(set);
		}
		StartNavFileReads();
			return summary;
		}

		std::vector<ParsedFile> ReadAll()
		{
			std::vector<ParsedFile> files;
			for (const auto& file : RuleFiles()) {
				files.push_back(ReadFile(file));
			}
			return files;
		}
	}

	Summary LoadRules()
	{
		ForgetFailedNavTargets();
		auto files = ReadAll();
		for (const auto& file : files) {
			for (const auto& error : file.errors) {
				SKSE::log::warn("{}", error);
			}
		}
		return InstallRules(std::move(files));
	}

	ReloadReport ReloadAll()
	{
		ReloadReport report;
		ForgetFailedNavTargets();
		auto         files = ReadAll();
		for (const auto& file : files) {
			report.errors.insert(report.errors.end(), file.errors.begin(), file.errors.end());
		}
		if (!report.errors.empty()) {
			report.refused = true;
			return report;
		}
		if (const auto before = Current()) {
			for (const auto& old : before->files) {
				if (std::ranges::none_of(files, [&](const ParsedFile& f) { return EqualsNoCase(f.fileName, old.fileName); })) {
					report.gone.push_back(old.ini ? old.patch : old.fileName);
				}
			}
		}
		report.summary = InstallRules(std::move(files));
		return report;
	}

	ReloadReport ReloadPatch(const std::string& a_name)
	{
		ReloadReport report;
		ForgetFailedNavTargets();
		const auto   before = Current();
		auto         files = before ? before->files : std::vector<ParsedFile>{};
		const auto   known = std::ranges::find_if(files, [&](const ParsedFile& f) { return f.ini && EqualsNoCase(f.patch, a_name); });

		const RuleFile* onDisk = nullptr;
		const auto      disk = RuleFiles();
		for (const auto& file : disk) {
			if (file.ini && EqualsNoCase(file.patch, a_name)) {
				onDisk = &file;
				break;
			}
		}
		std::string fileName;
		if (!onDisk) {
			if (known == files.end()) {
				report.notFound = true;
				return report;
			}
			report.gone.push_back(known->patch);
			files.erase(known);
		} else {
			auto parsed = ReadFile(*onDisk);
			if (!parsed.errors.empty()) {
				report.errors = std::move(parsed.errors);
				report.refused = true;
				return report;
			}
			fileName = parsed.fileName;
			if (known != files.end()) {
				*known = std::move(parsed);
			} else {
				// A new file: where it sorts among the patch files.
				const auto at = std::ranges::find_if(files, [&](const ParsedFile& f) { return f.ini && PatchFile::Less(parsed.patch, f.patch); });
				files.insert(at, std::move(parsed));
			}
		}
		report.summary = InstallRules(std::move(files));
		if (!fileName.empty()) {
			if (const auto now = Current()) {
				for (const auto& [id, active] : now->byDoor) {
					if (active.rule->ini && EqualsNoCase(active.rule->file, fileName)) {
						++report.fileDoors;
					}
				}
			}
		}
		return report;
	}

	NavResolution ResolveNavigation(const std::shared_ptr<NavTarget>& a_target, RE::TESObjectCELL* a_cell)
	{
		if (!a_target) {
			return {};
		}
		TryResolveNav(*a_target, a_cell, true);
		return NavResult(*a_target);
	}

	std::string WinnerOf(const RE::TESForm* a_form)
	{
		const auto* file = a_form ? a_form->GetFile(-1) : nullptr;
		return file ? std::string(file->GetFilename()) : std::string();
	}

	std::optional<ActiveEntry> ActiveFor(RE::FormID a_door)
	{
		const auto set = Current();
		if (!set) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_door);
		if (it == set->byDoor.end()) {
			return std::nullopt;
		}
		return ActiveEntry{ it->second.rule->file, it->second.rule->index, it->second.rule->ini };
	}

	std::optional<RuleInfo> RuleFor(RE::FormID a_door)
	{
		const auto set = Current();
		if (!set) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_door);
		if (it == set->byDoor.end()) {
			return std::nullopt;
		}
		const auto& active = it->second;
		RuleInfo    info;
		info.entry = ActiveEntry{ active.rule->file, active.rule->index, active.rule->ini };
		info.pending = IsPending(active);
		info.interior = DestInterior(active);
		info.world = DestWorld(active);
		{
			const auto position = PositionOf(active);
			info.position = { position.x, position.y, position.z };
		}
		if (active.nav) {
			RuleInfo::NavInfo nav;
			nav.mesh = active.nav->meshText;
			nav.triangle = active.nav->triangle;
			nav.winner = active.nav->winner;
			nav.approx = { active.nav->approx.x, active.nav->approx.y, active.nav->approx.z };
			switch (active.nav->state.load(std::memory_order_acquire)) {
			case kNavResolved:
				nav.state = active.nav->verified ? (active.nav->fromFile ? "resolved (read from the plugin file, confirmed by the loaded navmesh)" : "resolved (from the loaded navmesh)")
				                                 : "resolved (read from the plugin file; the loaded navmesh will confirm it once its cell has loaded)";
				nav.point = active.nav->centroid;
				break;
			case kNavFailed:
				nav.state = "failed: " + active.nav->reason;
				break;
			default:
				nav.state = active.nav->fileState == 1 ? "waiting for the plugin file to be read" : "waiting for its cell to load";
				break;
			}
			info.nav = std::move(nav);
		}
		info.placement = std::string(Rules::Name(active.rule->placement));
		info.who = std::string(Rules::Name(active.rule->who));
		info.prompt = active.rule->prompt;
		return info;
	}

	std::optional<Decision> Redirect(RE::TESObjectREFR* a_door, RE::TESObjectREFR* a_actor)
	{
		const auto set = Current();
		if (!a_door || !set || set->byDoor.empty()) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_door->GetFormID());
		if (it == set->byDoor.end()) {
			return std::nullopt;
		}
		const auto& active = it->second;
		const auto& rule = *active.rule;
		const bool  isPlayer = a_actor && a_actor->IsPlayerRef();

		std::string refused;
		if (rule.who == Rules::Who::kPlayer && !isPlayer) {
			refused = "rule is for the player only";
		} else if (rule.who == Rules::Who::kNpcs && isPlayer) {
			refused = "rule is for NPCs only";
		} else {
			refused = StateRefusal(rule, a_door);
		}
		if (!refused.empty()) {
			if (g_settings.trace) {
				SKSE::log::info("{} used door {}: {}: {}; door works normally", Name(a_actor), Name(a_door), rule.Label(), refused);
			}
			return std::nullopt;
		}

		if (isPlayer && active.nav && !active.nav->verified) {
			// 0.9: a triangle read from the plugin file is confirmed by the loaded navmesh as soon as its cell is in memory (main thread).
			TryResolveNav(*active.nav, nullptr, true);
		}
		auto*                      interior = DestInterior(active);
		auto*                      world = DestWorld(active);
		RE::NiPoint3               position = PositionOf(active);
		std::shared_ptr<NavTarget> navPending;
		if (active.nav && !interior && !world) {
			// A Door-Navmesh entry whose triangle isn't known yet. The player can look now (main thread); an NPC's use runs on an AI thread,
			// where the game's data isn't ours to read, so the door works normally for it this time.
			if (isPlayer) {
				TryResolveNav(*active.nav, nullptr, true);
				interior = DestInterior(active);
				world = DestWorld(active);
				position = PositionOf(active);
			}
			if (!interior && !world) {
				const auto state = active.nav->state.load(std::memory_order_acquire);
				if (!isPlayer || state == kNavFailed) {
					if (!active.nav->doorLogged.exchange(true)) {
						SKSE::log::info("{}: door {}: navmesh {} triangle {} {}; door works normally this time", rule.Label(), Name(a_door), active.nav->meshText,
							active.nav->triangle, state == kNavFailed ? "failed its checks" : "isn't resolved yet (not read from the plugin file yet, and its cell hasn't loaded)");
					}
					return std::nullopt;
				}
				// The player: go to the navmesh's cell, at its approximate location; the triangle's centroid is set once that cell has loaded.
				interior = active.nav->interior;
				world = active.nav->world;
				navPending = active.nav;
				SKSE::log::info("{}: door {}: navmesh {} triangle {} isn't resolved yet; sending the player to its cell at the approximate location ({:.1f}, {:.1f}, {:.1f}), the triangle's centroid follows once the cell has loaded",
					rule.Label(), Name(a_door), active.nav->meshText, active.nav->triangle, position.x, position.y, position.z);
			}
		}
		if (active.pending && !interior && !world) {
			// The exterior destination cell wasn't loaded when the rules were read: look again now (a form-ID lookup only).
			ResolvePending(*active.pending, nullptr);
			interior = DestInterior(active);
			world = DestWorld(active);
			if (!interior && !world) {
				if (!active.pending->doorLogged.exchange(true)) {
					SKSE::log::info("{}: door {}: destination cell {} not loaded yet; door works normally this time", rule.Label(), Name(a_door),
						active.pending->cellText);
				}
				return std::nullopt;
			}
		}

		Decision decision;
		decision.rule = active.rule;
		decision.interior = interior;
		decision.world = world;
		decision.position = position;
		decision.navPending = std::move(navPending);
		float heading = rule.angleDegrees ? Radians(*rule.angleDegrees) : 0.0f;
		if (rule.compassDegrees) {
			// A compass letter: the world heading is the letter plus the cell's north rotation. An interior that isn't loaded
			// yet may not know it; the player's is redone once the cell is loaded (Placement, at the end of the move).
			heading = Radians(*rule.compassDegrees) + NorthRotationOf(interior, world);
			decision.compassDegrees = rule.compassDegrees;
		}
		decision.angle = { isPlayer ? Radians(rule.tiltDegrees) : 0.0f, 0.0f, heading };
		decision.applyFacing = rule.ini;
		if (rule.doorFacing && isPlayer) {
			// 0.9: the heading is worked out at the end of the move, when the destination's cell is loaded (Placement::ApplyFacing). NPCs are
			// not turned: their arrival runs on an AI thread before the cell is loaded, so they keep heading 0 as for any entry without an angle.
			DoorFacingSpec spec;
			spec.away = rule.doorFacing->away;
			if (rule.doorFacing->door) {
				spec.named = true;
				spec.text = PatchFile::RefToken(*rule.doorFacing->door);
				spec.door = ResolveDoor(*rule.doorFacing->door);
			}
			decision.doorFacing = std::move(spec);
		}
		if (g_settings.trace) {
			SKSE::log::info("{} used door {}: {} -> {} ({:.1f}, {:.1f}, {:.1f}), placement {}", Name(a_actor), Name(a_door), rule.Label(),
				decision.interior ? Name(decision.interior) : Name(decision.world), decision.position.x, decision.position.y, decision.position.z,
				Rules::Name(rule.placement));
		}
		return decision;
	}

	bool PlannerHookWanted()
	{
		const auto path = (PluginsDir() / "DoorRedirect.ini").string();
		return GetPrivateProfileIntA("General", "bPlannerHook", 1, path.c_str()) != 0;
	}

	bool PlannerReverseWanted()
	{
		const auto path = (PluginsDir() / "DoorRedirect.ini").string();
		return GetPrivateProfileIntA("General", "bPlannerReverse", 1, path.c_str()) != 0;
	}

	bool TraceWantedAtLoad()
	{
		const auto path = (PluginsDir() / "DoorRedirect.ini").string();
		return GetPrivateProfileIntA("General", "bTrace", 0, path.c_str()) != 0;
	}

	bool PromptHookWanted()
	{
		const auto path = (PluginsDir() / "DoorRedirect.ini").string();
		return GetPrivateProfileIntA("General", "bPromptHook", 1, path.c_str()) != 0;
	}

	bool CoarseSearchHookWanted()
	{
		const auto path = (PluginsDir() / "DoorRedirect.ini").string();
		return GetPrivateProfileIntA("General", "bCoarseSearchHook", 1, path.c_str()) != 0;
	}

	// ---- 0.7b: the door prompt's text.
	namespace
	{
		// The names handed to the engine. The engine's name functions return a pointer to a BSFixedString that the caller copies
		// at once, so the pointee only has to outlive that copy; but a door can be redirected, reloaded, un-redirected, all while
		// a prompt is up, so no name points into a rule or a snapshot. Every name is interned here instead: one BSFixedString per
		// distinct text, kept for the life of the process (the table is leaked on purpose, so no destructor runs at exit, after
		// the engine's string pool is gone). std::unordered_map nodes never move, so a returned pointer stays valid however many
		// names are added later. At most one entry per rule (its prompt or its destination's name).
		struct NameTable
		{
			std::mutex                                    lock;
			std::unordered_map<std::string, RE::BSFixedString> names;
			RE::BSFixedString                             empty;
			bool                                          emptyMade{ false };
		};

		NameTable& Names()
		{
			static NameTable* table = new NameTable;
			return *table;
		}

		const RE::BSFixedString* Intern(std::string_view a_text)
		{
			auto&                  table = Names();
			const std::scoped_lock lock{ table.lock };
			if (a_text.empty()) {
				if (!std::exchange(table.emptyMade, true)) {
					table.empty = "";  // the pool's own empty string, as the engine's empty name is
				}
				return &table.empty;
			}
			const auto [it, inserted] = table.names.try_emplace(std::string(a_text));
			if (inserted) {
				it->second = it->first.c_str();
			}
			return &it->second;
		}

		// ID 20502 (TESWorldSpace + position -> the name of the place there: location, else the cell's name, else the world's;
		// the function the game's own door name reaches through 19643 for an exterior), verified at install.
		constexpr std::uint64_t kExteriorName = 20502;
		bool                    g_exteriorNameOk = false;
		using ExteriorNameFn = const RE::BSFixedString*(RE::TESWorldSpace*, const RE::NiPoint3*);

		std::optional<std::string> AutomaticName(RE::TESObjectCELL* a_interior, RE::TESWorldSpace* a_world, const RE::NiPoint3& a_position)
		{
			if (a_interior) {
				return std::string(a_interior->fullName.c_str());  // what 19643 returns for an interior: the cell's own full name
			}
			if (!a_world || !g_exteriorNameOk || !PlannerGuard::PositionOk(a_position.x, a_position.y, a_position.z)) {
				return std::nullopt;
			}
			static REL::Relocation<ExteriorNameFn> name{ REL::ID(kExteriorName) };
			const auto*                                  result = name(a_world, &a_position);
			return std::string(result ? result->c_str() : "");
		}
	}

	bool BindExteriorNameFunction()
	{
		static std::optional<bool> bound;
		if (!bound) {
			// 40 56 57 41 55 41 56 41 57 48 83 EC 40: the same bytes on 1.6.1170 and 1.7.104.
			constexpr std::array<std::uint8_t, 13> expected{ 0x40, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x40 };
			const auto* code = reinterpret_cast<const std::uint8_t*>(REL::ID(kExteriorName).address());
			bound = std::memcmp(code, expected.data(), expected.size()) == 0;
			if (!*bound) {
				SKSE::log::error("prompt: the exterior name function (ID {}) doesn't match 1.6.1170 / 1.7.104", kExteriorName);
			}
			g_exteriorNameOk = *bound;
		}
		return *bound;
	}

	std::optional<PromptName> PromptFor(RE::TESObjectREFR* a_door)
	{
		const auto set = Current();
		if (!a_door || !set || set->byDoor.empty()) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_door->GetFormID());
		if (it == set->byDoor.end()) {
			return std::nullopt;
		}
		const auto& active = it->second;
		const auto& rule = *active.rule;
		auto*       interior = DestInterior(active);
		auto*       world = DestWorld(active);
		// The prompt is the player's view: a rule for NPCs only leaves it alone; so does an entry that waits for its cell (it keeps
		// the vanilla destination, so it keeps the vanilla name), and a door the rule's state checks refuse.
		if (!WhoAllows(rule, true) || (!interior && !world) || !StateRefusal(rule, a_door).empty()) {
			return std::nullopt;
		}
		if (rule.prompt && !rule.prompt->empty()) {
			return PromptName{ *rule.prompt, true };
		}
		const auto position = PositionOf(active);
		if (auto name = AutomaticName(interior, interior ? nullptr : world, position)) {
			return PromptName{ std::move(*name), false };
		}
		return std::nullopt;
	}

	const RE::BSFixedString* PromptNameFor(RE::TESObjectREFR* a_door)
	{
		const auto name = PromptFor(a_door);
		return name ? Intern(name->text) : nullptr;
	}

	const RE::BSFixedString* PromptEmpty()
	{
		return Intern({});
	}

	bool HasRule(RE::FormID a_door)
	{
		const auto set = Current();
		return set && set->byDoor.contains(a_door);
	}

	RE::NiPointer<RE::TESObjectREFR> LinkedDoor(RE::TESObjectREFR* a_door, RE::RefHandle* a_handle)
	{
		RE::NiPointer<RE::TESObjectREFR> partner;
		const auto*                      extra = a_door ? a_door->extraList.GetByType<RE::ExtraTeleport>() : nullptr;
		if (!extra || !extra->teleportData || !extra->teleportData->linkedDoor) {
			return partner;
		}
		const auto handle = extra->teleportData->linkedDoor.native_handle();
		if (a_handle) {
			*a_handle = handle;
		}
		if (!RE::TESObjectREFR::LookupByHandle(handle, partner)) {
			partner.reset();
		}
		return partner;
	}

	bool DecisionLeadsInto(const Decision& a_decision, RE::TESObjectCELL* a_cell)
	{
		if (!a_cell) {
			return false;
		}
		std::uint32_t destInterior = a_decision.interior ? a_decision.interior->GetFormID() : 0;
		std::uint32_t destExterior = 0;
		if (!a_decision.interior && a_decision.world && !a_cell->IsInteriorCell() && a_cell->GetRuntimeData().worldSpace == a_decision.world) {
			if (const auto* cell = ExteriorCell(a_decision.world, a_decision.position)) {
				destExterior = cell->GetFormID();
			}
		}
		return PlannerGuard::DestinationIsCell(destInterior, destExterior, a_cell->GetFormID());
	}

	int ProcessLevel(RE::TESObjectREFR* a_actor)
	{
		auto* actor = a_actor ? a_actor->As<RE::Actor>() : nullptr;
		auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
		return process ? static_cast<int>(process->processLevel.underlying()) : -1;
	}

	int CellState(RE::TESObjectCELL* a_cell)
	{
		return a_cell ? static_cast<int>(a_cell->cellState.underlying()) : -1;
	}

	namespace
	{
		// What the NPC side of a rule says about a door: destination and position only (the caller has checked `who` and that the
		// destination exists). nullopt when the door's state refuses the rule.
		std::optional<Decision> NpcViewDecision(const Active& a_active, RE::TESObjectREFR* a_door)
		{
			const auto& rule = *a_active.rule;
			if (!StateRefusal(rule, a_door).empty()) {
				return std::nullopt;
			}
			Decision decision;
			decision.rule = a_active.rule;
			decision.interior = DestInterior(a_active);
			decision.world = DestWorld(a_active);
			decision.position = PositionOf(a_active);
			return decision;
		}
	}

	// Runs on the AI/job threads, once per door edge the planner expands: only the immutable snapshot is read, and the
	// door reference is looked up only for a door that has a rule at all.
	std::optional<Decision> RedirectForPlanner(RE::FormID a_doorId, RE::RefHandle a_handle)
	{
		const auto set = Current();
		if (!set || set->byDoor.empty()) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_doorId);
		if (it == set->byDoor.end()) {
			return std::nullopt;
		}
		const auto& active = it->second;
		if (!WhoAllows(*active.rule, false)) {  // no actor here: a rule for the player alone doesn't change NPC routes
			return std::nullopt;
		}
		if (!DestInterior(active) && !DestWorld(active)) {
			return std::nullopt;  // still waiting for its exterior destination cell: the vanilla route stays
		}
		RE::NiPointer<RE::TESObjectREFR> door;
		if (!a_handle || !RE::TESObjectREFR::LookupByHandle(a_handle, door) || !door || door->GetFormID() != a_doorId) {
			return std::nullopt;
		}
		return NpcViewDecision(active, door.get());
	}

	// Runs on the AI/job threads, once per door the coarse search reads: the immutable snapshot only.
	std::optional<Decision> RedirectForSearch(RE::TESObjectREFR* a_door)
	{
		const auto set = Current();
		if (!a_door || !set || set->byDoor.empty()) {
			return std::nullopt;
		}
		const auto it = set->byDoor.find(a_door->GetFormID());
		if (it == set->byDoor.end() || !WhoAllows(*it->second.rule, false) || (!DestInterior(it->second) && !DestWorld(it->second))) {
			return std::nullopt;
		}
		return NpcViewDecision(it->second, a_door);
	}
}

namespace Game
{
	namespace
	{
		struct PatchContents
		{
			std::string             patch;
			std::vector<Rules::Rule> rules;
		};

		std::vector<PatchContents> ReadPatches()
		{
			std::vector<PatchContents> all;
			for (const auto& file : RuleFiles()) {
				if (file.ini) {
					all.push_back({ file.patch, PatchFile::Parse(ReadText(file.path), file.path.filename().string()).rules });
				}
			}
			return all;
		}

		// The interior cell or worldspace a rule's destination is in (form ID), 0 if unknown.
		RE::FormID SpaceOf(const Rules::Rule& a_rule, LiveForms& a_live)
		{
			if (a_rule.cell) {
				if (const auto* cell = Resolve<RE::TESObjectCELL>(*a_rule.cell, a_live)) {
					if (cell->IsInteriorCell()) {
						return cell->GetFormID();
					}
					const auto* world = cell->GetRuntimeData().worldSpace;
					return world ? world->GetFormID() : 0;
				}
				// The destination names a worldspace (what the game writes for an exterior). An exterior cell that isn't
				// loaded yet gives 0: that entry is skipped by the nearby check.
				if (a_rule.cellMayBeExterior) {
					if (const auto* world = Resolve<RE::TESWorldSpace>(*a_rule.cell, a_live)) {
						return world->GetFormID();
					}
				}
			} else if (a_rule.world) {
				if (const auto* world = Resolve<RE::TESWorldSpace>(*a_rule.world, a_live)) {
					return world->GetFormID();
				}
			}
			return 0;
		}

		RE::FormID DoorIdOf(const Rules::FormRef& a_ref, LiveForms& a_live)
		{
			if (a_ref.IsEditorId()) {
				const auto* door = Resolve<RE::TESObjectREFR>(a_ref, a_live);
				return door ? door->GetFormID() : 0;
			}
			return RuntimeId(a_ref);
		}
	}

	RE::FormID ResolveDoor(const Rules::FormRef& a_ref)
	{
		LiveForms live;
		return DoorIdOf(a_ref, live);
	}

	std::size_t EntriesInPatch(const std::string& a_patch, RE::FormID a_door)
	{
		LiveForms live;
		for (const auto& patch : ReadPatches()) {
			if (EqualsNoCase(patch.patch, a_patch)) {
				return PatchFile::CountMatching(patch.rules, [&](const Rules::Rule& r) { return DoorIdOf(r.door, live) == a_door; });
			}
		}
		return 0;
	}

	std::vector<FileCount> FilesWithEntries(RE::FormID a_door)
	{
		LiveForms              live;
		std::vector<FileCount> files;
		for (const auto& patch : ReadPatches()) {
			if (const auto n = PatchFile::CountMatching(patch.rules, [&](const Rules::Rule& r) { return DoorIdOf(r.door, live) == a_door; })) {
				files.push_back({ patch.patch, n });
			}
		}
		return files;
	}

	std::vector<PatchFile::Hit> NearbyDestinations(RE::FormID a_door, RE::FormID a_space, const RE::NiPoint3& a_position)
	{
		LiveForms                   live;
		std::vector<PatchFile::Hit> hits;
		for (const auto& patch : ReadPatches()) {
			auto found = PatchFile::Nearby(patch.patch, patch.rules,
				[&](const Rules::Rule& r) { return DoorIdOf(r.door, live) == a_door && SpaceOf(r, live) == a_space; }, { a_position.x, a_position.y, a_position.z });
			hits.insert(hits.end(), found.begin(), found.end());
		}
		PatchFile::SortNearest(hits);
		return hits;
	}
}

namespace Game
{
	namespace
	{
		// A cell finished loading: resolve the entries waiting for exactly that cell (cheap: compares form IDs).
		class CellSink : public RE::BSTEventSink<RE::TESCellFullyLoadedEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESCellFullyLoadedEvent* a_event, RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*) override
			{
				if (a_event && a_event->cell) {
					const auto set = Current();
					if (set && !set->navs.empty()) {
						// 0.8: a Door-Navmesh entry whose navmesh is in the cell that has just loaded: read it now.
						for (const auto& nav : set->navs) {
							if (!nav->verified && nav->state.load(std::memory_order_acquire) != kNavFailed && IsCellOfTarget(*nav, a_event->cell)) {
								const bool wasWaiting = nav->state.load(std::memory_order_acquire) == kNavPending;
								TryResolveNav(*nav, a_event->cell, true);
								if (wasWaiting && nav->state.load(std::memory_order_acquire) == kNavResolved) {
									for (const auto& [doorId, active] : set->byDoor) {
										if (active.nav == nav) {
											LogReturnDoor(*set, doorId, active);
										}
									}
								}
							}
						}
					}
					if (set && !set->pendings.empty()) {
						for (const auto& pending : set->pendings) {
							if (pending->cellId == a_event->cell->GetFormID() && ResolvePending(*pending, a_event->cell)) {
								if (const auto it = set->byDoor.find(pending->doorId); it != set->byDoor.end()) {
									LogReturnDoor(*set, pending->doorId, it->second);
								}
							}
						}
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	void InstallCellEvents()
	{
		static CellSink sink;
		if (auto* events = RE::ScriptEventSourceHolder::GetSingleton()) {
			events->AddEventSink<RE::TESCellFullyLoadedEvent>(&sink);
		}
	}
}

// ---- 0.7: patch checks (the analysis is Checks.cpp; this feeds it from the game)
namespace Game
{
	namespace
	{
		std::mutex                             g_doorMapLock;
		std::shared_ptr<const Checks::DoorMap> g_doorMap;

		std::shared_ptr<const Checks::DoorMap> CurrentDoorMap()
		{
			const std::scoped_lock lock{ g_doorMapLock };
			return g_doorMap;
		}

		// Editor ID, else token, else the form ID.
		std::string Label(const RE::TESForm* a_form)
		{
			if (!a_form) {
				return "(unknown)";
			}
			if (auto edid = EditorId(a_form); !edid.empty()) {
				return edid;
			}
			if (auto token = FormToken(a_form); !token.empty()) {
				return token;
			}
			return std::format("{:08X}", a_form->GetFormID());
		}

		std::string DoorToken(RE::FormID a_id)
		{
			if (const auto* form = RE::TESForm::LookupByID(a_id)) {
				if (auto token = FormToken(form); !token.empty()) {
					return token;
				}
			}
			return std::format("{:08X}", a_id);
		}

		bool IsLoadDoor(RE::TESObjectREFR* a_ref)
		{
			const auto* base = a_ref ? a_ref->GetBaseObject() : nullptr;
			return base && base->Is(RE::FormType::Door) && a_ref->extraList.HasType(RE::ExtraDataType::kTeleport);
		}

		// The doors that stand in a cell: the known ones, else (a loaded cell) its references. nullopt = can't tell.
		std::optional<std::size_t> DoorsIn(RE::TESObjectCELL* a_cell, const Checks::DoorMap& a_map)
		{
			if (const auto it = a_map.inCell.find(a_cell->GetFormID()); it != a_map.inCell.end()) {
				return it->second;
			}
			if (!a_cell->IsAttached()) {
				return std::nullopt;
			}
			std::size_t count = 0;
			a_cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				if (IsLoadDoor(a_ref)) {
					++count;
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			return count;
		}

		std::optional<Checks::Grid> GridOfCell(const RE::TESObjectCELL* a_cell)
		{
			if (!a_cell || a_cell->IsInteriorCell()) {
				return std::nullopt;
			}
			const auto* data = a_cell->GetRuntimeData().cellData.exterior;
			if (!data) {
				return std::nullopt;
			}
			return Checks::Grid{ data->cellX, data->cellY };
		}
	}

	void BuildDoorMap()
	{
		const auto started = std::chrono::steady_clock::now();
		auto       map = std::make_shared<Checks::DoorMap>();

		// The pointers first, under the form map's read lock; everything else after it is released.
		std::vector<RE::TESObjectREFR*> refs;
		{
			const auto& [forms, lock] = RE::TESForm::GetAllForms();
			const RE::BSReadLockGuard guard{ lock };
			if (forms) {
				for (const auto& [id, form] : *forms) {
					if (form && form->Is(RE::FormType::Reference)) {
						refs.push_back(static_cast<RE::TESObjectREFR*>(form));
					}
				}
			}
		}
		for (auto* ref : refs) {
			if (ref->IsDeleted() || !IsLoadDoor(ref)) {
				continue;
			}
			const auto* extra = ref->extraList.GetByType<RE::ExtraTeleport>();
			if (!extra || !extra->teleportData) {
				continue;
			}
			++map->considered;
			Checks::DoorRec rec;
			rec.id = ref->GetFormID();
			if (const auto* cell = ref->GetParentCell()) {
				rec.cell = cell->GetFormID();
				rec.cellInterior = cell->IsInteriorCell();
			}
			if (const auto partner = LinkedDoor(ref)) {
				rec.linked = partner->GetFormID();
				if (const auto* cell = partner->GetParentCell()) {
					rec.dest = cell->GetFormID();
					rec.destInterior = cell->IsInteriorCell();
				}
				if (const auto back = LinkedDoor(partner.get())) {
					rec.mutual = back->GetFormID() == rec.id;
				}
			}
			if (!rec.dest) {
				++map->unresolved;
			}
			map->doors.emplace(rec.id, rec);
		}
		map->Index();
		map->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
		SKSE::log::info("Door map: {} load door(s) found among {} reference(s) in memory, {} without a linked door in memory (their cell isn't loaded), {:.1f} ms",
			map->considered, refs.size(), map->unresolved, map->milliseconds);
		const std::scoped_lock lock{ g_doorMapLock };
		g_doorMap = std::move(map);
	}

	std::optional<std::string> InteriorWithoutExit(RE::TESObjectCELL* a_cell)
	{
		if (!a_cell || !a_cell->IsInteriorCell()) {
			return std::nullopt;
		}
		if (!CurrentDoorMap()) {
			BuildDoorMap();
		}
		const auto map = CurrentDoorMap();
		if (!map) {
			return std::nullopt;
		}
		const auto doors = DoorsIn(a_cell, *map);
		return doors && *doors == 0 ? std::optional<std::string>(Label(a_cell)) : std::nullopt;
	}

	std::optional<std::string> InteriorWithoutExit(const Rules::FormRef& a_destination)
	{
		LiveForms live;
		return InteriorWithoutExit(Resolve<RE::TESObjectCELL>(a_destination, live));
	}

	namespace
	{
		// The 0.7 check input for the active entries (a_patch empty) or one patch file's entries; a_risks adds the 0.10 risk summaries.
		Checks::Input BuildCheckInput(const RuleSet& a_set, const std::shared_ptr<const Checks::DoorMap>& a_map, const std::string& a_patch, bool a_risks)
		{
		const auto* set = &a_set;
		const auto& map = a_map;
		const bool fileMode = !a_patch.empty();
		const auto fileName = a_patch + std::string(PatchFile::kSuffix);

		Checks::Input input;
		input.map = map.get();
		input.cellName = [](std::uint32_t a_id) { return Label(RE::TESForm::LookupByID(a_id)); };
		input.doorName = [](std::uint32_t a_id) { return DoorToken(a_id); };
		for (const auto& [id, active] : set->byDoor) {
			const auto* interior = DestInterior(active);
			input.redirects[id] = { id, active.rule->who, interior ? interior->GetFormID() : 0u };
		}

		LiveForms live;
		std::unordered_map<std::string, std::string> fileTexts;  // 0.10: patch file name -> its text, for the risk comments
		for (const auto& status : set->statuses) {
			const auto& rule = *status.rule;
			if (fileMode ? !(rule.ini && EqualsNoCase(rule.file, fileName)) : status.state == Checks::State::kShadowed) {
				continue;
			}
			Checks::Entry e;
			e.file = rule.file;
			e.ini = rule.ini;
			e.line = rule.index;
			e.who = rule.who;
			e.state = status.state;
			e.reason = status.reason;
			e.doorId = status.doorId;
			e.doorToken = rule.door.IsEditorId() ? std::format("edid:{}~{}", rule.door.editorId, rule.door.plugin) : std::format("0x{:X}~{}", rule.door.localId, rule.door.plugin);
			if (status.doorId) {
				if (const auto* door = RE::TESForm::LookupByID(status.doorId)) {
					if (auto token = FormToken(door); !token.empty()) {
						e.doorToken = std::move(token);
					}
				}
			}

			// Where the entry leads.
			RE::TESObjectCELL* interior = nullptr;
			RE::TESWorldSpace* world = nullptr;
			if (status.state == Checks::State::kActive) {
				if (const auto it = set->byDoor.find(status.doorId); it != set->byDoor.end() && it->second.rule == status.rule) {
					const auto& active = it->second;
					if (active.nav) {
						TryResolveNav(*active.nav, nullptr, true);  // the navmesh may be loaded by now
						if (active.nav->state.load(std::memory_order_acquire) == kNavFailed) {
							e.state = Checks::State::kInvalid;
							e.reason = active.nav->reason;
						} else if (IsPending(active)) {
							e.state = Checks::State::kPending;
							e.navPending = std::format("navmesh {} triangle {} (winner {})", active.nav->meshText, active.nav->triangle, active.nav->winner);
						}
					} else if (IsPending(active)) {
						e.state = Checks::State::kPending;
						e.destCellToken = active.pending->cellText;
					}
					interior = DestInterior(active);
					world = DestWorld(active);
				}
			} else if (status.state == Checks::State::kShadowed) {
				if (rule.cell) {
					auto* cell = Resolve<RE::TESObjectCELL>(*rule.cell, live);
					if (cell && cell->IsInteriorCell()) {
						interior = cell;
					} else if (cell) {
						world = cell->GetRuntimeData().worldSpace;
					} else if (rule.cellMayBeExterior) {
						world = Resolve<RE::TESWorldSpace>(*rule.cell, live);
					}
				} else if (rule.world) {
					world = Resolve<RE::TESWorldSpace>(*rule.world, live);
				}
			}
			if (rule.doorFacing) {
				e.facingWord = rule.doorFacing->away ? "door-away" : "door-facing";
				if (rule.doorFacing->door) {
					e.facingDoor = PatchFile::RefToken(*rule.doorFacing->door);
					const auto doorId = ResolveDoor(*rule.doorFacing->door);
					e.facingDoorKnown = doorId && RE::TESForm::LookupByID<RE::TESObjectREFR>(doorId);
				}
			}
			if (interior) {
				e.destInterior = interior->GetFormID();
				e.destName = Label(interior);
				e.destDoors = DoorsIn(interior, *map);
			} else if (world) {
				e.destName = Label(world);
			}

			// An exterior cell named as the destination: is the entry's position in that cell?
			if (status.state != Checks::State::kInvalid && e.state != Checks::State::kPending && rule.cell && rule.cellMayBeExterior) {
				const auto* cell = Resolve<RE::TESObjectCELL>(*rule.cell, live);
				if (cell && !cell->IsInteriorCell()) {
					e.namesCell = true;
					e.cellName = Label(cell);
					e.cellGrid = GridOfCell(cell);
					const auto gx = ExteriorGrid::Index(rule.position[0]);
					const auto gy = ExteriorGrid::Index(rule.position[1]);
					if (gx && gy) {
						e.positionGrid = Checks::Grid{ *gx, *gy };
					}
				}
			}
			if (a_risks && rule.ini && e.state == Checks::State::kActive && status.doorId) {
				auto text = fileTexts.find(rule.file);
				if (text == fileTexts.end()) {
					text = fileTexts.emplace(rule.file, ReadText(PatchDir() / rule.file)).first;
				}
				const auto          block = PatchFile::RiskBlockAbove(text->second, rule.index);
				Checks::RiskSummary summary;
				auto*               door = RE::TESForm::LookupByID<RE::TESObjectREFR>(status.doorId);
				if (door && door->GetParentCell()) {
					auto risks = Risk::Evaluate(door);
					if (e.destInterior && e.destDoors && *e.destDoors == 0) {
						risks.findings.push_back(Risks::NoWayOut(e.destName));
						Risks::Sort(risks.findings);
					}
					const auto counts = Risks::Count(risks.findings);
					summary.high = counts.high;
					summary.medium = counts.medium;
					summary.outOfDate = Risks::CommentsDiffer(block.lines, risks.findings);
				} else {
					// The door isn't in memory: the summary is what the file says.
					summary.fromComments = true;
					for (const auto& line : block.lines) {
						if (const auto comment = Risks::ParseComment(line)) {
							(comment->severity == Risks::Severity::kHigh ? summary.high : (comment->severity == Risks::Severity::kMedium ? summary.medium : summary.low))++;
						}
					}
				}
				e.risk = summary;
			}
			input.entries.push_back(std::move(e));
		}
		return input;
		}
	}

	CheckReport CheckPatches(const std::string& a_patch, bool a_risks)
	{
		CheckReport report;
		const auto  set = Current();
		if (!CurrentDoorMap()) {
			BuildDoorMap();
		}
		const auto map = CurrentDoorMap();
		if (!set || !map) {
			return report;
		}
		report.mapDoors = map->considered;
		report.mapUnresolved = map->unresolved;
		if (!a_patch.empty() && std::ranges::none_of(set->files, [&](const ParsedFile& f) { return f.ini && EqualsNoCase(f.patch, a_patch); })) {
			report.found = false;
			return report;
		}
		report.result = Checks::Run(BuildCheckInput(*set, map, a_patch, a_risks));
		return report;
	}

	CheckReport RunLoadChecks()
	{
		BuildDoorMap();
		const auto started = std::chrono::steady_clock::now();
		auto       report = CheckPatches({});
		SKSE::log::info("{} ({:.1f} ms)", report.result.Summary(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
		for (const auto& line : report.result.lines) {
			if (line.kind == Checks::Kind::kProblem) {
				SKSE::log::warn("{}", line.text);
			} else {
				SKSE::log::info("{}", line.text);
			}
		}
		return report;
	}
}

// ---- 0.11: what the plugin scanner needs from the running game, copied on the main thread before its worker starts
namespace Game
{
	namespace
	{
		std::string KeyOfForm(const RE::TESForm* a_form)
		{
			return PluginScan::KeyMaker::FromToken(FormToken(a_form)).value_or(std::string());
		}

		const RE::TESForm* LocationOfCell(const RE::TESObjectCELL* a_cell)
		{
			const auto* extra = a_cell ? a_cell->extraList.GetByType<RE::ExtraLocation>() : nullptr;
			return extra ? extra->location : nullptr;
		}

		PluginScan::DoorState StateOfDoor(RE::TESObjectREFR* a_ref, const std::string& a_xtelKey)
		{
			PluginScan::DoorState state;
			if (!a_ref) {
				return state;
			}
			state.known = true;
			state.key = KeyOfForm(a_ref);
			state.label = FormToken(a_ref);
			state.edid = EditorId(a_ref);
			if (const auto* base = a_ref->GetBaseObject()) {
				state.baseKey = KeyOfForm(base);
				state.baseLabel = FormToken(base);
			}
			if (const auto* cell = a_ref->GetParentCell()) {
				state.cellKey = KeyOfForm(cell);
			}
			state.disabled = a_ref->IsDisabled();
			state.pos = { a_ref->GetPositionX(), a_ref->GetPositionY(), a_ref->GetPositionZ() };
			state.xtelKey = a_xtelKey;
			return state;
		}
	}

	std::shared_ptr<PluginScan::Context> CaptureScanContext()
	{
		auto ctx = std::make_shared<PluginScan::Context>();
		const auto set = Current();
		if (!CurrentDoorMap()) {
			BuildDoorMap();
		}
		const auto map = CurrentDoorMap();
		auto*      handler = RE::TESDataHandler::GetSingleton();
		if (handler) {
			for (const auto* file : handler->files) {
				if (file && file->compileIndex != 0xFF) {
					ctx->loadOrder.push_back(Lower(file->GetFilename()));
					if (file->IsLight()) {
						ctx->keys.light.insert(Lower(file->GetFilename()));
					}
				}
			}
		}
		if (!set || !map) {
			ctx->note = "the rules or the door map were not available: the comparison with your patches was skipped";
			return ctx;
		}
		ctx->map = *map;
		ctx->check = BuildCheckInput(*set, map, {}, false);
		ctx->check.map = nullptr;

		// Door and cell keys and the names the check lines use.
		std::unordered_map<RE::FormID, std::string> cellKeys;
		const auto cellKey = [&](RE::FormID a_id) -> const std::string& {
			auto it = cellKeys.find(a_id);
			if (it == cellKeys.end()) {
				it = cellKeys.emplace(a_id, a_id ? KeyOfForm(RE::TESForm::LookupByID(a_id)) : std::string()).first;
			}
			return it->second;
		};
		for (const auto& [id, rec] : map->doors) {
			const auto key = KeyOfForm(RE::TESForm::LookupByID(id));
			if (key.empty()) {
				continue;
			}
			ctx->idOfKey[key] = id;
			if (rec.cell) {
				const auto& cell = cellKey(rec.cell);
				if (!cell.empty()) {
					ctx->idOfKey[cell] = rec.cell;
					ctx->cellOfDoor[key] = cell;
					if (rec.cellInterior) {
						ctx->interiors.insert(cell);
					}
				}
			}
			if (rec.dest && rec.destInterior) {
				const auto& cell = cellKey(rec.dest);
				if (!cell.empty()) {
					ctx->idOfKey[cell] = rec.dest;
					ctx->interiors.insert(cell);
				}
			}
		}

		std::vector<std::pair<RE::FormID, const Active*>> actives;
		for (const auto& [id, active] : set->byDoor) {
			actives.emplace_back(id, &active);
		}
		std::ranges::sort(actives, [](const auto& a, const auto& b) {
			return std::tie(a.second->rule->file, a.second->rule->index) < std::tie(b.second->rule->file, b.second->rule->index);
		});
		for (const auto& [doorId, active] : actives) {
			PluginScan::EntryCtx e;
			Checks::Entry        where;
			where.file = active->rule->file;
			where.ini = active->rule->ini;
			where.line = active->rule->index;
			e.where = Checks::Where(where);
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(doorId);
			RE::NiPointer<RE::TESObjectREFR> partner;
			if (door) {
				partner = LinkedDoor(door);
			}
			e.counterpart = StateOfDoor(partner.get(), {});
			e.door = StateOfDoor(door, e.counterpart.key);
			if (!door) {
				e.door.label = DoorToken(doorId);
				e.door.key = PluginScan::KeyMaker::FromToken(e.door.label).value_or(std::string());
			}
			const auto fill = [&](const RE::TESObjectCELL* a_cell, std::string& a_key, std::string& a_label, std::string& a_loc) {
				if (!a_cell) {
					return;
				}
				a_key = KeyOfForm(a_cell);
				a_label = Label(a_cell);
				a_loc = KeyOfForm(LocationOfCell(a_cell));
				ctx->names[a_cell->GetFormID()] = a_label;
				if (a_cell->IsInteriorCell()) {
					ctx->interiors.insert(a_key);
				}
			};
			fill(door ? door->GetParentCell() : nullptr, e.originKey, e.originLabel, e.originLocKey);
			fill(partner ? partner->GetParentCell() : nullptr, e.vanillaKey, e.vanillaLabel, e.vanillaLocKey);
			fill(DestInterior(*active), e.redirectKey, e.redirectLabel, e.redirectLocKey);
			ctx->names[doorId] = e.door.label;
			if (partner) {
				ctx->names[partner->GetFormID()] = e.counterpart.label;
			}
			if (active->nav) {
				e.hasNav = true;
				e.navLabel = active->nav->meshText;
				e.navOwner = active->nav->owner;
				e.navLocal = active->nav->localId;
				e.navWinner = active->nav->winner;
				if (!e.navOwner.empty()) {
					e.navKey = ctx->keys.Make(e.navOwner, e.navLocal);
				}
			}
			if (door && door->GetParentCell()) {
				const auto counts = Risks::Count(Risk::Evaluate(door).findings);
				e.knownHigh = counts.high;
				e.knownMedium = counts.medium;
			}
			ctx->entries.push_back(std::move(e));
		}
		for (const auto& [id, rec] : ctx->map.doors) {
			if (const auto it = ctx->names.find(rec.dest); rec.dest && it == ctx->names.end()) {
				// only the destinations of entry doors matter for the lines; others fall back to the hex ID
				(void)rec;
			}
		}
		ctx->check.cellName = [names = &ctx->names](std::uint32_t a_id) {
			const auto it = names->find(a_id);
			return it != names->end() ? it->second : std::format("{:08X}", a_id);
		};
		ctx->check.doorName = ctx->check.cellName;
		// the destination cells of the entries' doors, for the lines the checks write
		for (const auto& e : ctx->check.entries) {
			if (const auto it = ctx->map.doors.find(e.doorId); it != ctx->map.doors.end()) {
				if (it->second.dest) {
					ctx->names.try_emplace(it->second.dest, Label(RE::TESForm::LookupByID(it->second.dest)));
				}
				if (it->second.linked) {
					ctx->names.try_emplace(it->second.linked, DoorToken(it->second.linked));
				}
			}
		}
		return ctx;
	}
}

// ---- 0.9: door-facing / door-away
namespace Game
{
	DoorFacingResult ResolveDoorFacing(const DoorFacingSpec& a_spec, RE::TESObjectREFR* a_actor, const RE::NiPoint3& a_arrival)
	{
		DoorFacingResult out;
		const char*      word = a_spec.away ? "door-away" : "door-facing";
		const auto       finish = [&](bool a_found, std::string a_why) {
            out.found = a_found;
            out.why = std::move(a_why);
            return out;
        };
		auto* cell = a_actor ? a_actor->GetParentCell() : nullptr;
		if (!cell) {
			SKSE::log::warn("{}: the player is not in a cell; heading 0", word);
			return finish(false, "the player is not in a cell");
		}
		const auto spotOf = [](RE::TESObjectREFR* a_ref) {
			Facing::DoorSpot spot;
			spot.id = a_ref->GetFormID();
			spot.x = a_ref->GetPositionX();
			spot.y = a_ref->GetPositionY();
			spot.z = a_ref->GetPositionZ();
			spot.rotZ = a_ref->GetAngleZ();
			return spot;
		};
		const auto usable = [](RE::TESObjectREFR* a_ref) { return a_ref && !a_ref->IsDeleted() && !a_ref->IsDisabled() && a_ref->GetParentCell(); };

		Facing::DoorSpot spot;
		if (a_spec.named) {
			auto* ref = a_spec.door ? RE::TESForm::LookupByID<RE::TESObjectREFR>(a_spec.door) : nullptr;
			if (!a_spec.door) {
				const auto why = std::format("door {} isn't known (its plugin isn't loaded, or nothing matches)", a_spec.text);
				SKSE::log::warn("{}: {}; heading 0", word, why);
				return finish(false, why);
			}
			if (!usable(ref)) {
				const auto why = std::format("door {:08X} ({}) isn't in memory, or is deleted or disabled", a_spec.door, a_spec.text);
				SKSE::log::warn("{}: {}; heading 0", word, why);
				return finish(false, why);
			}
			const auto* doorCell = ref->GetParentCell();
			const bool  sameSpace = cell->IsInteriorCell() ? doorCell == cell : (!doorCell->IsInteriorCell() && doorCell->GetRuntimeData().worldSpace == cell->GetRuntimeData().worldSpace);
			if (!sameSpace) {
				const auto why = std::format("door {:08X} ({}) is in {}, not in the cell or worldspace the player arrived in ({})", a_spec.door, a_spec.text, Name(doorCell), Name(cell));
				SKSE::log::warn("{}: {}; heading 0", word, why);
				return finish(false, why);
			}
			spot = spotOf(ref);
		} else {
			// The cells that can hold a door near the arrival point: the player's own, and outdoors the persistent cell (load doors are
			// usually persistent) and the eight cells around.
			std::vector<RE::TESObjectCELL*> cells{ cell };
			if (!cell->IsInteriorCell()) {
				if (auto* world = cell->GetRuntimeData().worldSpace) {
					cells.push_back(world->persistentCell);
					for (int dx = -1; dx <= 1; ++dx) {
						for (int dy = -1; dy <= 1; ++dy) {
							cells.push_back(ExteriorCell(world, { a_arrival.x + static_cast<float>(dx) * ExteriorGrid::kCellSize, a_arrival.y + static_cast<float>(dy) * ExteriorGrid::kCellSize, 0.0f }));
						}
					}
				}
			}
			std::erase(cells, nullptr);
			std::ranges::sort(cells);
			cells.erase(std::unique(cells.begin(), cells.end()), cells.end());

			std::unordered_set<RE::FormID> ids;
			// The door map (0.7) knows the load doors that stand in each of these cells ...
			if (const auto map = CurrentDoorMap()) {
				for (const auto& [id, rec] : map->doors) {
					if (std::ranges::any_of(cells, [&](const RE::TESObjectCELL* c) { return c->GetFormID() == rec.cell; })) {
						ids.insert(id);
					}
				}
			}
			// ... and the loaded cells' own references add any it doesn't (a door in a cell that wasn't loaded when it was built).
			for (auto* c : cells) {
				if (c == cell || c->IsAttached()) {
					c->ForEachReference([&](RE::TESObjectREFR* a_ref) {
						if (IsLoadDoor(a_ref)) {
							ids.insert(a_ref->GetFormID());
						}
						return RE::BSContainer::ForEachResult::kContinue;
					});
				}
			}
			std::vector<Facing::DoorSpot> candidates;
			for (const auto id : ids) {
				if (auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id); usable(ref) && IsLoadDoor(ref)) {
					candidates.push_back(spotOf(ref));
				}
			}
			const auto nearest = Facing::Nearest(candidates, a_arrival.x, a_arrival.y, a_arrival.z);
			if (!nearest) {
				const auto why = std::format("no load door within {:.0f} units of the arrival point ({:.1f}, {:.1f}, {:.1f}) in {} ({} candidate(s))", Facing::kNearestDoorRange, a_arrival.x, a_arrival.y,
					a_arrival.z, Name(cell), candidates.size());
				SKSE::log::warn("{}: {}; heading 0", word, why);
				return finish(false, why);
			}
			spot = candidates[*nearest];
		}

		out.door = spot.id;
		out.heading = Facing::Heading(a_spec.away, spot.x, spot.y, spot.rotZ, a_arrival.x, a_arrival.y);
		out.distance = std::sqrt((spot.x - a_arrival.x) * (spot.x - a_arrival.x) + (spot.y - a_arrival.y) * (spot.y - a_arrival.y) + (spot.z - a_arrival.z) * (spot.z - a_arrival.z));
		out.found = true;
		SKSE::log::info("{}: door {} ({:08X}{}), {:.0f} units from the arrival point ({:.1f}, {:.1f}, {:.1f}), rotation z {:.1f} degrees -> heading {:.1f} degrees ({} the door)", word,
			Name(RE::TESForm::LookupByID(spot.id)), spot.id, a_spec.named ? ", named" : ", nearest", out.distance, a_arrival.x, a_arrival.y, a_arrival.z, spot.rotZ * 180.0f / Facing::kPi,
			out.heading * 180.0f / Facing::kPi, a_spec.away ? "away from" : "facing");
		return out;
	}
}
