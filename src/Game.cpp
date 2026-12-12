#include "Game.h"

#include "Crc32.h"
#include "ExteriorGrid.h"
#include "PatchFile.h"
#include "PlannerGuard.h"

namespace Game
{
	namespace
	{
		constexpr float kPi = 3.14159265358979323846f;

		struct Settings
		{
			bool trace{ false };
			bool editing{ false };  // bEnableEditing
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
		};

		RE::TESObjectCELL* DestInterior(const Active& a_active)
		{
			return a_active.interior ? a_active.interior : (a_active.pending ? a_active.pending->interior.load(std::memory_order_acquire) : nullptr);
		}

		RE::TESWorldSpace* DestWorld(const Active& a_active)
		{
			return a_active.world ? a_active.world : (a_active.pending ? a_active.pending->world.load(std::memory_order_acquire) : nullptr);
		}

		// Whether the entry has no destination yet (so the door works normally and the planner leaves it alone).
		bool IsPending(const Active& a_active)
		{
			return a_active.pending && !DestInterior(a_active) && !DestWorld(a_active);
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

		// Immutable once built; hooks (AI threads) take a shared_ptr to it under the lock and read it freely.
		struct RuleSet
		{
			std::unordered_map<RE::FormID, Active> byDoor;
			std::vector<ParsedFile>                files;  // JSON files first, then patch files, in precedence order
			std::vector<std::shared_ptr<Pending>>  pendings;  // entries still waiting for their exterior destination cell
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
			g_settings.editing = GetPrivateProfileIntA("General", "bEnableEditing", 0, path.c_str()) != 0;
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
		return g_settings.editing;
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
					if (reason.empty() && rule->cell) {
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
						++summary.skipped;
						continue;
					}
					if (const auto it = set->byDoor.find(doorId); it != set->byDoor.end()) {
						SKSE::log::info("{}: door {:08X} already uses {} (the first valid entry wins); entry unused", label, doorId, it->second.rule->Label());
						++summary.skipped;
						continue;
					}
					std::string destName;
					if (entry.pending) {
						SKSE::log::info("{}: destination cell {} not loaded yet (exterior cells exist only once their area has loaded); the entry waits for it", label,
							entry.pending->cellText);
						destName = std::format("cell {} (waiting for it to load)", entry.pending->cellText);
						set->pendings.push_back(entry.pending);
					} else {
						destName = entry.interior ? Name(entry.interior) : Name(entry.world);
					}
					SKSE::log::info("{}: door {:08X} -> {} ({:.1f}, {:.1f}, {:.1f}), placement {}, who {}", label, doorId, destName,
						rule->position[0], rule->position[1], rule->position[2], Rules::Name(rule->placement), Rules::Name(rule->who));
					set->byDoor.emplace(doorId, std::move(entry));
				}
		}
		summary.doors = set->byDoor.size();
		LogReturnDoors(*set);
		SKSE::log::info("Rules: {} file(s), {} entr(ies) read, {} door(s) redirected ({} waiting for their cell to load), {} entr(ies) not used; trace {}", summary.files,
			summary.entries, summary.doors, set->pendings.size(), summary.skipped, g_settings.trace ? "on" : "off");
		set->files = std::move(a_files);
		{
			const std::scoped_lock lock{ g_setLock };
			g_set = std::move(set);
		}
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
		info.position = active.rule->position;
		info.placement = std::string(Rules::Name(active.rule->placement));
		info.who = std::string(Rules::Name(active.rule->who));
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

		auto* interior = DestInterior(active);
		auto* world = DestWorld(active);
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
		decision.position = { rule.position[0], rule.position[1], rule.position[2] };
		float heading = rule.angleDegrees ? Radians(*rule.angleDegrees) : 0.0f;
		if (rule.compassDegrees) {
			// A compass letter: the world heading is the letter plus the cell's north rotation. An interior that isn't loaded
			// yet may not know it; the player's is redone once the cell is loaded (Placement, at the end of the move).
			heading = Radians(*rule.compassDegrees) + NorthRotationOf(interior, world);
			decision.compassDegrees = rule.compassDegrees;
		}
		decision.angle = { isPlayer ? Radians(rule.tiltDegrees) : 0.0f, 0.0f, heading };
		decision.applyFacing = rule.ini;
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
		const auto& rule = *active.rule;
		if (!WhoAllows(rule, false)) {  // no actor here: a rule for the player alone doesn't change NPC routes
			return std::nullopt;
		}
		const auto interior = DestInterior(active);
		const auto world = DestWorld(active);
		if (!interior && !world) {
			return std::nullopt;  // still waiting for its exterior destination cell: the vanilla route stays
		}
		RE::NiPointer<RE::TESObjectREFR> door;
		if (!a_handle || !RE::TESObjectREFR::LookupByHandle(a_handle, door) || !door || door->GetFormID() != a_doorId) {
			return std::nullopt;
		}
		if (!StateRefusal(rule, door.get()).empty()) {
			return std::nullopt;
		}
		Decision decision;
		decision.rule = active.rule;
		decision.interior = interior;
		decision.world = world;
		decision.position = { rule.position[0], rule.position[1], rule.position[2] };
		return decision;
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
