#include "Console.h"

#include "Game.h"
#include "Hooks.h"
#include "PatchFile.h"
#include "Placement.h"
#include "Risk.h"
#include "Scanner.h"
#include "Session.h"

#include <shellapi.h>

namespace Console
{
	namespace
	{
		using Session::Confirm;

		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() &&
			       std::ranges::equal(a_lhs, a_rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		std::string_view Trim(std::string_view a_text)
		{
			const auto start = a_text.find_first_not_of(" \t\r\n");
			if (start == std::string_view::npos) {
				return {};
			}
			return a_text.substr(start, a_text.find_last_not_of(" \t\r\n") - start + 1);
		}

		// The first word, and what follows it (trimmed).
		std::string_view FirstWord(std::string_view a_text, std::string_view& a_rest)
		{
			a_text = Trim(a_text);
			const auto end = a_text.find_first_of(" \t");
			const auto word = a_text.substr(0, end);
			a_rest = end == std::string_view::npos ? std::string_view{} : Trim(a_text.substr(end));
			return word;
		}

		constexpr float kPi = 3.14159265358979323846f;

		constexpr std::string_view kEditingOff = "DR: Editing is turned off. Set bEnableEditing = 1 in Data\\SKSE\\Plugins\\DoorRedirect.ini, then run 'dr reload'.";

		// What the previous `dr` command left waiting for "run again" (reset by every command).
		Confirm g_previous = Confirm::kNone;

		// ---- the player and the saved positions

		RE::PlayerCharacter* Player()
		{
			return RE::PlayerCharacter::GetSingleton();
		}

		RE::TESWorldSpace* WorldOf(RE::TESObjectCELL* a_cell)
		{
			if (!a_cell || a_cell->IsInteriorCell()) {
				return nullptr;
			}
			auto* world = a_cell->GetRuntimeData().worldSpace;
			if (!world) {
				if (auto* player = Player()) {
					world = player->GetWorldspace();
				}
			}
			return world;
		}

		std::optional<Session::Spot> CurrentSpot()
		{
			auto* player = Player();
			auto* cell = player ? player->GetParentCell() : nullptr;
			if (!cell) {
				return std::nullopt;
			}
			Session::Spot spot;
			spot.cell = cell->GetFormID();
			if (const auto* world = WorldOf(cell)) {
				spot.world = world->GetFormID();
			}
			spot.position = player->GetPosition();
			spot.angleX = player->GetAngleX();
			spot.angleZ = player->GetAngleZ();
			return spot;
		}

		bool SaveDoorSpot()
		{
			const auto spot = CurrentSpot();
			if (!spot) {
				Print("DR: The player isn't in a loaded cell.");
				return false;
			}
			Session::Get().doorSpot = spot;
			return true;
		}

		// TESObjectREFR::MoveTo_Impl (private in CommonLib; same ID as its own wrapper).
		void MoveTo(RE::TESObjectREFR* a_ref, RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world, const RE::NiPoint3& a_position, const RE::NiPoint3& a_rotation)
		{
			using Fn = void(RE::TESObjectREFR*, const RE::ObjectRefHandle&, RE::TESObjectCELL*, RE::TESWorldSpace*, const RE::NiPoint3&, const RE::NiPoint3&);
			static REL::Relocation<Fn> fn{ RELOCATION_ID(56227, 56626) };
			const RE::ObjectRefHandle  none;
			fn(a_ref, none, a_cell, a_world, a_position, a_rotation);
		}

		bool TeleportPlayer(RE::FormID a_cellId, RE::FormID a_worldId, const RE::NiPoint3& a_position, float a_angleX, float a_angleZ)
		{
			auto* player = Player();
			auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_cellId);
			auto* world = a_worldId ? RE::TESForm::LookupByID<RE::TESWorldSpace>(a_worldId) : nullptr;
			if (!player || !cell) {
				Print("DR: The saved cell is no longer available.");
				return false;
			}
			if (!cell->IsInteriorCell()) {
				if (!world) {
					Print("DR: The saved worldspace is no longer available.");
					return false;
				}
				if (auto* exterior = Game::ExteriorCell(world, a_position)) {
					cell = exterior;
				}
			}
			MoveTo(player, cell, world, a_position, { a_angleX, 0.0f, a_angleZ });
			return true;
		}

		double NormalizedDegrees(float a_radians)
		{
			double degrees = std::fmod(static_cast<double>(a_radians) * 180.0 / kPi, 360.0);
			return degrees < 0.0 ? degrees + 360.0 : degrees;
		}

		std::string DestPlace(const Session::DestReg& a_dest)
		{
			auto text = std::format("CELL-edid:{}:{}", a_dest.cellEdid, a_dest.cellToken);
			if (a_dest.world) {
				text += std::format("\nWRLD-edid:{}:{}", a_dest.worldEdid, a_dest.worldToken);
			}
			return text;
		}

		std::string DestCoords(const Session::DestReg& a_dest)
		{
			return std::format("x:{};y:{};z:{}", PatchFile::Fixed2(a_dest.x), PatchFile::Fixed2(a_dest.y), PatchFile::Fixed2(a_dest.z));
		}

		// The prompt of the entry being built as `status` and `print-dest` show it.
			std::string PromptShown(const std::optional<std::string>& a_prompt)
			{
				return a_prompt ? std::format("\"{}\"", *a_prompt) : "automatic (the destination's name)";
			}

			// The destination as shown after set-destination and by print-dest.
		std::string DestText(std::string_view a_first, const Session::DestReg& a_dest)
		{
			return std::format("{}\nPosition: {}\nHeading: x:{};y:{};z:{}\n{}\nWho: {}", a_first, DestCoords(a_dest), PatchFile::Fixed2(a_dest.tiltDegrees),
				PatchFile::Fixed2(a_dest.rollDegrees), a_dest.facingText.empty() ? PatchFile::Fixed2(a_dest.angleDegrees) : a_dest.facingText + " (worked out on arrival)", DestPlace(a_dest),
				Rules::Name(Session::Get().who));
		}

		std::string DoorLabel()
		{
			return Session::Get().door ? Session::Get().door->token : "none";
		}

		// ---- commands

		// The console's selected reference if it is a load door; else prints why and returns null.
		RE::NiPointer<RE::TESObjectREFR> UsableSelection(bool a_requireLoadDoor = true)
		{
			auto selected = RE::Console::GetSelectedRef();
			if (!selected) {
				return nullptr;
			}
			const auto* base = selected->GetBaseObject();
			if (!base || !base->Is(RE::FormType::Door)) {
				Print("DR: Selection not a door. Select a door (or nothing) then run again or 'dr help' for more options.");
				return nullptr;
			}
			if (a_requireLoadDoor && !selected->extraList.HasType(RE::ExtraDataType::kTeleport)) {
				Print("DR: Selection is a door that doesn't lead anywhere (not a load door). Select a load door (or nothing) then run again or 'dr help' for more options.");
				return nullptr;
			}
			return selected;
		}

		void AddDoor(std::string_view)
		{
			auto& s = Session::Get();
			if (s.door && g_previous != Confirm::kAddDoor) {
				s.confirm = Confirm::kAddDoor;
				Print("DR: Door already registered. Run the command again to replace it, 'dr print-door' to see the registration, or 'dr tp-to-door' to visit it.");
				return;
			}
			if (!SaveDoorSpot()) {
				return;
			}
			if (RE::Console::GetSelectedRef()) {
				const auto selected = UsableSelection();
				if (!selected) {
					return;
				}
				const auto token = Game::FormToken(selected.get());
				if (token.empty()) {
					Print("DR: The selected door has no plugin file (it was created in game), so it can't be registered.");
					return;
				}
				Session::RegisterDoor(selected.get(), token);
				auto text = Session::DoorSuccessText(token);
				for (const auto& extra : { Session::EntriesText(selected->GetFormID()), Session::NearbyText(), RiskWarningText(selected.get()) }) {
					if (!extra.empty()) {
						text += "\n" + extra;
					}
				}
				Print(text);
				return;
			}
			s.capture = Session::Capture::kAdd;
			Print("DR: Registration:: You can 1. Select a door and run 'dr add-door' again, or 2. close console and activate or walk through a door or run 'dr help' for more options.");
		}

		struct PickedDoor
		{
			RE::FormID  id{ 0 };
			std::string token;
		};

		// The door a command works on: the argument (0x<hex>~<plugin> or edid:<edid>~<plugin>), else the console's selection.
		// a_nothing is set when there was neither (the caller then waits for a door the player uses, or falls back to another door).
		// On any other failure the reason is printed and nullopt returned.
		std::optional<PickedDoor> PickDoor(std::string_view a_tail, bool& a_nothing, bool a_requireLoadDoor = true)
		{
			a_nothing = false;
			if (!a_tail.empty()) {
				const auto ref = PatchFile::ParseFormRef(a_tail);
				if (!ref) {
					Print(std::format("DR: '{}' is not a door. Use 0x<hex>~<plugin> or edid:<editor id>~<plugin>.", a_tail));
					return std::nullopt;
				}
				const auto id = Game::ResolveDoor(*ref);
				if (!id) {
					Print(std::format("DR: Door '{}' not found (the plugin isn't loaded, or no reference has that editor ID).", a_tail));
					return std::nullopt;
				}
				auto token = ref->IsEditorId() ? Game::FormToken(RE::TESForm::LookupByID(id)) : std::format("0x{:X}~{}", ref->localId, ref->plugin);
				if (token.empty()) {
					token = std::string(a_tail);
				}
				return PickedDoor{ id, std::move(token) };
			}
			if (RE::Console::GetSelectedRef()) {
				const auto selected = UsableSelection(a_requireLoadDoor);
				if (!selected) {
					return std::nullopt;
				}
				auto token = Game::FormToken(selected.get());
				if (token.empty()) {
					Print("DR: The selected door has no plugin file (it was created in game).");
					return std::nullopt;
				}
				return PickedDoor{ selected->GetFormID(), std::move(token) };
			}
			a_nothing = true;
			return std::nullopt;
		}

		void CheckConflicts(std::string_view a_tail)
		{
			bool       nothing = false;
			const auto door = PickDoor(a_tail, nothing);
			if (nothing) {
				if (!SaveDoorSpot()) {
					return;
				}
				Session::Get().capture = Session::Capture::kCheck;
				Print("DR: Conflict check: close the console and activate or walk through a door, or run 'dr cancel'.");
			} else if (door) {
				Print(Session::ConflictText(door->token, Game::FilesWithEntries(door->id)));
			}
		}

		// The patch name a command argument gives: --<n>-- (a line of the last list-patches), or a name (a trailing _DOOR or
		// _DOOR.ini is dropped). Prints why and returns false if it names nothing usable.
		bool ResolvePatchNumber(int a_number, std::string& a_name)
		{
			const auto& s = Session::Get();
			if (a_number < 1 || static_cast<std::size_t>(a_number) > s.listed.size()) {
				Print(std::format("DR: No patch number {}. Run 'dr list-patches' to list patch files", a_number));
				return false;
			}
			a_name = s.listed[static_cast<std::size_t>(a_number - 1)];
			return true;
		}

		bool ResolvePatchName(std::string_view a_tail, std::string& a_name)
		{
			if (a_tail.empty()) {
				Print("DR: Patch filename required. Run 'dr list-patches' to list patch files");
				return false;
			}
			if (const auto number = PatchFile::ParseListNumber(a_tail)) {
				return ResolvePatchNumber(*number, a_name);
			}
			if (const auto normalized = PatchFile::NormalizeName(a_tail)) {
				a_name = *normalized;
				return true;
			}
			Print("DR: Invalid patch filename.");
			return false;
		}

		void OpenFile(std::string_view a_tail)
		{
			std::string name;
			if (!ResolvePatchName(a_tail, name)) {
				return;
			}
			std::error_code ec;
			const auto      path = std::filesystem::absolute(Game::PatchDir() / (name + std::string(PatchFile::kSuffix)), ec);
			if (ec || !std::filesystem::exists(path)) {
				Print(std::format("DR: No patch file '{}'. Run 'dr list-patches' to list patch files", name));
				return;
			}
			const auto result = reinterpret_cast<std::intptr_t>(ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
			if (result <= 32) {
				Print(std::format("DR: Could not open '{}{}' (Windows error {}).", name, PatchFile::kSuffix, result));
				return;
			}
			Print(std::format("DR: Opened '{}{}' in your default editor.", name, PatchFile::kSuffix));
		}

		void PrintDoor(std::string_view)
		{
			auto& s = Session::Get();
			if (!s.door) {
				Print("DR: No door is registered. Run 'dr add-door' to begin or 'dr help' for more options.");
				return;
			}
			Print(std::format("DR: Registered door: '{}'", s.door->token));
		}

		void DeregDoor(std::string_view)
		{
			auto& s = Session::Get();
			if (!s.door) {
				Print("DR: No door is registered. Run 'dr add-door' to begin or 'dr help' for more options.");
			} else if (g_previous == Confirm::kDeregDoor) {
				s.door.reset();
				Print("DR: Door deregistered. Run 'dr add-door' to start again, or 'dr help' for more options.");
			} else {
				s.confirm = Confirm::kDeregDoor;
				Print(std::format("DR: Are you sure you want to deregister door: {}? If so, run command again or 'dr help' for more options.", s.door->token));
			}
		}

		void TpToDoor(std::string_view)
		{
			const auto& s = Session::Get();
			if (!s.doorSpot) {
				Print("DR: No door registered. Register a door first or run 'dr help' for more options.");
				return;
			}
			TeleportPlayer(s.doorSpot->cell, s.doorSpot->world, s.doorSpot->position, s.doorSpot->angleX, s.doorSpot->angleZ);
		}

		void Destination(std::string_view a_tail)
		{
			auto& s = Session::Get();
			auto* player = Player();
			auto* cell = player ? player->GetParentCell() : nullptr;
			if (!cell) {
				Print("DR: The player isn't in a loaded cell.");
				return;
			}
			const bool force = EqualsNoCase(a_tail, "force");
			if (!a_tail.empty() && !force) {
				Print(std::format("DR: Unknown option '{}'. Use 'force' or nothing.", a_tail));
				return;
			}
			const auto position = player->GetPosition();
			double     z = position.z;
			std::string placement = force ? "exact" : "navmesh";

			if (!force) {
				const auto floorZ = Placement::FloorBelow(player, position, 100000.0f);
				const bool again = g_previous == Confirm::kTooHigh && s.tooHigh && s.tooHigh->cell == cell->GetFormID() && floorZ &&
				                   (s.tooHigh->position - position).Length() <= 16.0f;
				if (again) {
					z = *floorZ + 3.0f;  // check 1 is settled: the recommended z, then check 2
				} else if (!floorZ) {
					Print(std::format("DR: Current z-pos: {} appears too high and there is no ground below. Move and run again, or run 'dr set-destination force' to force-set this position.",
						PatchFile::Fixed2(position.z)));
					return;
				} else if (position.z - *floorZ > 100.0f) {
					s.confirm = Confirm::kTooHigh;
					s.tooHigh = Session::TooHigh{ cell->GetFormID(), position };
					Print(std::format("DR: Current z-pos: {} appears too high.\n   1. Run command again to set destination to recommended safe z-pos of: {} or\n   2. run 'dr set-destination force' to force-set this position.",
						PatchFile::Fixed2(position.z), PatchFile::Fixed2(*floorZ + 3.0f)));
					return;
				}
				const auto probe = Placement::ProbeNavmesh(cell, { position.x, position.y, *floorZ });
				if (!probe.on) {
					Print("DR: Current position not on a NAVM triangle. This causes NPC_ movement issues and possibly other unpredictable behavior. Move to a different pos and run 'dr navm-check' or run 'dr set-destination force' to force-set this position.");
					return;
				}
			}

			Session::DestReg dest;
			dest.cell = cell->GetFormID();
			auto* world = WorldOf(cell);
			dest.world = world ? world->GetFormID() : 0;
			dest.x = position.x;
			dest.y = position.y;
			dest.z = z;
			dest.angleDegrees = NormalizedDegrees(player->GetAngleZ());
			dest.tiltDegrees = static_cast<double>(player->GetAngleX()) * 180.0 / kPi;
			dest.rollDegrees = static_cast<double>(player->GetAngleY()) * 180.0 / kPi;
			dest.placement = placement;
			dest.cellToken = Game::FormToken(cell);
			dest.cellEdid = Game::EditorId(cell);
			if (world) {
				dest.worldToken = Game::FormToken(world);
				dest.worldEdid = Game::EditorId(world);
			}
			if (dest.cellToken.empty() || (world && dest.worldToken.empty())) {
				Print("DR: This cell has no plugin file (it was created in game), so it can't be used as a destination.");
				return;
			}
			s.dest = dest;
			auto text = DestText("DR: Destination registered:", dest) + "\nRun 'dr write-patch' to save the entry or 'dr help' for more options.";
			if (!s.door) {
				text += "\n\nNOTE: No DOOR is registered yet! Travel to door and run 'dr add-door'";
			}
			if (const auto nearby = Session::NearbyText(); !nearby.empty()) {
				text += "\n" + nearby;
			}
			Print(text);
		}

		void NavmCheck(std::string_view)
		{
			auto* player = Player();
			auto* cell = player ? player->GetParentCell() : nullptr;
			if (!cell) {
				Print("DR: The player isn't in a loaded cell.");
				return;
			}
			auto position = player->GetPosition();
			if (const auto floorZ = Placement::FloorBelow(player, position, 100000.0f)) {
				position.z = *floorZ;
			}
			const auto probe = Placement::ProbeNavmesh(cell, position);
			if (probe.on) {
				std::string text = "DR: Current position is on a NAVM triangle.";
				// 0.8: which one, ready to paste into a Door-Navmesh entry.
				const auto hit = Placement::FindNavmeshTriangle(cell, position);
				if (hit.on) {
					const auto token = Game::FormToken(RE::TESForm::LookupByID(hit.mesh));
					const auto mesh = token.empty() ? Game::TokenOfFormId(hit.mesh) : token;
					const auto winner = Game::WinnerOf(RE::TESForm::LookupByID(hit.mesh));
					if (mesh.empty() || winner.empty()) {
						text += "\nDR: Its navmesh form couldn't be named, so there is nothing to paste.";
					} else {
						text += "\nDR: " + PatchFile::NavmeshFragment(mesh, hit.triangle, winner);
						text += "\nDR: Door-Navmesh fields (door|navmesh|triangle|winner): <door>|" + PatchFile::NavmeshFields(mesh, hit.triangle, winner);
					}
				}
				Print(text);
			} else if (!probe.any) {
				Print("DR: Current position not on a NAVM triangle. This cell has no NAVM triangles loaded.");
			} else {
				Print(std::format("DR: Current position not on a NAVM triangle. Nearest NAVM triangle is {:.1f} units away.", probe.distance));
			}
		}

		void PrintDest(std::string_view)
		{
			const auto& s = Session::Get();
			if (!s.dest) {
				Print("DR: No destination is registered. Run 'dr set-destination' to begin or 'dr help' for more options.");
				return;
			}
			Print(DestText("DR: Registered destination:", *s.dest) + "\nPrompt: " + PromptShown(s.prompt));
		}

		void DeregDest(std::string_view)
		{
			auto& s = Session::Get();
			if (!s.dest) {
				Print("DR: No destination is registered. Run 'dr set-destination' to begin or 'dr help' for more options.");
			} else if (g_previous == Confirm::kDeregDest) {
				s.dest.reset();
				Print("DR: Destination deregistered. Run 'dr set-destination' to start again, or 'dr help' for more options.");
			} else {
				s.confirm = Confirm::kDeregDest;
				Print("DR: Are you sure you want to deregister the destination? If so, run command again or 'dr help' for more options.");
			}
		}

		void TpToDest(std::string_view)
		{
			const auto& s = Session::Get();
			if (!s.dest) {
				Print("DR: No destination registered. Register a destination first or run 'dr help' for more options.");
				return;
			}
			const auto& d = *s.dest;
			TeleportPlayer(d.cell, d.world, { static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z) },
				static_cast<float>(d.tiltDegrees * kPi / 180.0), static_cast<float>(d.angleDegrees * kPi / 180.0));
		}

		void Cancel(std::string_view)
		{
			auto& s = Session::Get();
			if (s.capture == Session::Capture::kCheck) {
				s.capture = Session::Capture::kNone;
				Print("DR: Conflict check canceled.");
			} else if (s.capture == Session::Capture::kInfo) {
				s.capture = Session::Capture::kNone;
				Print("DR: Door info canceled.");
			} else if (s.capture == Session::Capture::kAdd) {
				s.capture = Session::Capture::kNone;
				Print("DR: Door registration canceled. Run 'dr add-door' to start registration or 'dr help' for more options.");
			} else if (!Game::EditingEnabled()) {
				Print(kEditingOff);  // waiting captures can always be canceled; ending a patch is editing
			} else if (!s.patch.empty() || s.door || s.dest) {
				if (g_previous == Confirm::kCancel) {
					s.patch.clear();
					s.door.reset();
					s.dest.reset();
					s.doorSpot.reset();
					s.who = Rules::Who::kAll;
					s.prompt.reset();
					Print("DR: Patch creation ended");
				} else {
					s.confirm = Confirm::kCancel;
					Print("DR: Running this command again will cancel patch creation.");
				}
			} else {
				Print(Scanner::Running() ? "DR: Nothing to cancel here." : "DR: Nothing to cancel.");
			}
			if (Scanner::Running()) {
				Print("DR: A plugin scan is running: 'dr cancel-scan' stops it.");
			}
		}

		// ---- patch files

		std::vector<std::string> PatchNames()
		{
			std::vector<std::string> names;
			std::error_code          ec;
			for (const auto& entry : std::filesystem::directory_iterator(Game::PatchDir(), ec)) {
				const auto name = entry.path().filename().string();
				const auto suffix = PatchFile::kSuffix;
				if (entry.is_regular_file(ec) && name.size() > suffix.size() && EqualsNoCase(std::string_view(name).substr(name.size() - suffix.size()), suffix)) {
					names.push_back(name.substr(0, name.size() - suffix.size()));
				}
			}
			PatchFile::SortNames(names);
			return names;
		}

		void Patch(std::string_view a_tail)
		{
			auto&       s = Session::Get();
			std::string name;
			if (!ResolvePatchName(a_tail, name)) {
				return;
			}
			s.patch = name;
			std::error_code exists_ec;
			s.patchFileExisted = std::filesystem::exists(Game::PatchDir() / (name + std::string(PatchFile::kSuffix)), exists_ec);
			Print(std::format("DR: Patch registration ready for patch-filename: \"{}\". Next, run: 'dr add-door' or 'dr help' for more options.", name));
		}

		// The Door / Door-Conditional entries in a patch file.
		std::size_t EntryCount(const std::string& a_patch)
		{
			std::string text;
			{
				std::ifstream in(Game::PatchDir() / (a_patch + std::string(PatchFile::kSuffix)), std::ios::binary);
				text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			}
			return PatchFile::CountEntries(text);
		}

		void ListPatches(std::string_view a_tail)
		{
			auto&      s = Session::Get();
			const auto names = PatchNames();
			if (names.empty()) {
				s.listed.clear();
				s.listPage = 0;
				Print("DR: No patch files in Data\\DoorRedirect. Run 'dr patch <name>' to start one.");
				return;
			}
			const int  pages = PatchFile::MakePage(names, 1).pages;
			const auto want = PatchFile::ResolvePage(a_tail, s.listPage, pages);
			if (!want) {
				Print(std::format("DR: '{}' is not a page. Use 'dr list-patches [<page>|next|prev]'.", a_tail));
				return;
			}
			const auto page = PatchFile::MakePage(names, *want);
			s.listed = names;
			s.listPage = page.page;
			std::string text = "DR: Run 'dr patch --<line-number>--' to use filename\nDR: Run 'dr open-file --<line-number>--' to open it in your editor";
			for (std::size_t i = 0; i < page.names.size(); ++i) {
				text += "\n" + PatchFile::ListLine(page.firstNumber + static_cast<int>(i), page.names[i], EntryCount(page.names[i]));
			}
			text += std::format("\nPage {} of {}. 'dr list-patches next|prev|<page>'", page.page, page.pages);
			Print(text);
		}

		bool WriteAtomically(const std::filesystem::path& a_file, const std::string& a_content, std::string& a_error)
		{
			std::error_code ec;
			std::filesystem::create_directories(a_file.parent_path(), ec);
			if (ec) {
				a_error = ec.message();
				return false;
			}
			auto tmp = a_file;
			tmp += ".tmp";
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				out.write(a_content.data(), static_cast<std::streamsize>(a_content.size()));
				out.flush();
				if (!out) {
					a_error = "could not write the temporary file " + tmp.string();
					return false;
				}
			}
			if (!MoveFileExW(tmp.c_str(), a_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
				a_error = std::system_category().message(static_cast<int>(GetLastError()));
				std::filesystem::remove(tmp, ec);
				return false;
			}
			return true;
		}

		void WritePatch(std::string_view a_note)
		{
			auto& s = Session::Get();
			if (s.patch.empty()) {
				Print("DR: No patch file chosen. Run 'dr patch <name>' first or 'dr help' for more options.");
				return;
			}
			if (!s.door || !s.dest) {
				const char* what = !s.door && !s.dest ? "door or destination" : (!s.door ? "door" : "destination");
				Print(std::format("DR: No {} has been registered. Register first and then run 'dr write-patch'. Run 'dr help' for more options.", what));
				return;
			}
			const auto& d = *s.dest;
			const auto  entry = PatchFile::FormatEntry({ s.door->token, d.world ? d.worldToken : d.cellToken, d.x, d.y, d.z, d.angleDegrees, d.tiltDegrees, d.placement, std::string(Rules::Name(s.who)), s.prompt.value_or(""), d.facingText });
			const auto  fileName = s.patch + std::string(PatchFile::kSuffix);
			const auto  path = Game::PatchDir() / fileName;

			std::string old;
			{
				std::ifstream in(path, std::ios::binary);
				if (in) {
					old.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
				}
			}
			// 0.10: what the risk rules find at the door goes in as comments above the entry.
			Risk::Report riskReport;
			std::string  riskNote;
			if (auto* doorRef = RE::TESForm::LookupByID<RE::TESObjectREFR>(s.door->ref); doorRef && doorRef->GetParentCell()) {
				riskReport = Risk::Evaluate(doorRef);
				if (!d.world) {
					if (auto without = Game::InteriorWithoutExit(RE::TESForm::LookupByID<RE::TESObjectCELL>(d.cell))) {
						riskReport.findings.push_back(Risks::NoWayOut(*without));
						Risks::Sort(riskReport.findings);
					}
				}
			} else {
				riskNote = "DR: The door isn't in memory (its cell isn't loaded), so no risk comments were written. Run 'dr refresh-risks' later, near the door.";
			}
			const auto  riskLines = Risks::CommentLines(riskReport.findings);
			const auto  appended = PatchFile::Append(old, a_note, riskLines, entry);
			std::string error;
			if (!WriteAtomically(path, appended.content, error)) {
				Print(std::format("DR: Could not write '{}': {}", path.string(), error));
				return;
			}
			const auto doorToken = s.door->token;
			const auto doorRef = s.door->ref;
			Print(std::format("DR: Patch for door '{}':'{}' appended to patch file: '{}'", Session::PluginOf(doorToken), Session::IdOf(doorToken), s.patch));
			if (!riskLines.empty()) {
				const auto counts = Risks::Count(riskReport.findings);
				Print(std::format("DR: {} risk comment(s) ({} high) were written above the entry ('; DR-RISK ...'). 'dr list-entries' shows them as a count; 'dr refresh-risks' rewrites them.", riskLines.size(), counts.high));
			}
			if (!riskNote.empty()) {
				Print(riskNote);
			}
			SKSE::log::info("dr write-patch: {} line {}: {}", fileName, appended.entryLine, entry);
			s.door.reset();
			s.dest.reset();
			s.who = Rules::Who::kAll;  // the next entry starts with who = all again
			s.prompt.reset();          // ... and with the automatic prompt
			s.patchFileExisted = true;

			// Takes effect right away.
			Game::LoadRules();
			const auto active = Game::ActiveFor(doorRef);
			if (!active) {
				Print("DR: NOTE: this door has no active entry (the entry was not accepted). See DoorRedirect.log.");
			} else if (EqualsNoCase(active->file, fileName) && active->ini && active->index == appended.entryLine) {
				Print(std::format("DR: This entry is now used for door {}: {} line {}.", doorToken, active->file, active->index));
			} else {
				Print(std::format("DR: NOTE: an earlier entry for this door is used instead: {} {} {}.", active->file, active->ini ? "line" : "rule", active->index));
			}
		}

		// ---- 0.6: the entries of a patch file

		// The file a command works on: the given one (a number from list-patches, or a name), else the open patch, else the file
		// the last list-entries showed. Prints why and returns false if there is none.
		bool ResolveFile(bool a_has, const std::optional<int>& a_number, const std::string& a_name, std::string& a_out, std::string_view a_example)
		{
			const auto& s = Session::Get();
			if (a_has) {
				return a_number ? ResolvePatchNumber(*a_number, a_out) : ResolvePatchName(a_name, a_out);
			}
			a_out = !s.patch.empty() ? s.patch : s.entriesFile;
			if (a_out.empty()) {
				Print(std::format("DR: Which patch file? Run 'dr list-patches' and give the file first, e.g. '{}'.", a_example));
				return false;
			}
			return true;
		}

		bool ReadPatch(const std::string& a_name, std::string& a_text)
		{
			std::ifstream in(Game::PatchDir() / (a_name + std::string(PatchFile::kSuffix)), std::ios::binary);
			if (!in) {
				Print(std::format("DR: No patch file '{}'. Run 'dr list-patches' to list patch files", a_name));
				return false;
			}
			a_text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			return true;
		}

		// dr list-entries [<file>] [next|prev|<page>]
		void ListEntries(std::string_view a_tail)
		{
			auto&       s = Session::Get();
			const auto  args = PatchFile::ParseListArgs(a_tail);
			std::string name;
			std::string text;
			if (!ResolveFile(args.hasFile, args.fileNumber, args.fileName, name, "dr list-entries --2--") || !ReadPatch(name, text)) {
				return;
			}
			const auto entries = PatchFile::ListEntries(text);
			const bool sameFile = EqualsNoCase(name, s.entriesFile);
			s.entriesFile = name;
			if (entries.empty()) {
				s.entriesPage = 0;
				Print(std::format("DR: Entries in '{}' (0):\nDR: This file has no entries yet.", name));
				return;
			}
			std::vector<std::string> lines;
			for (const auto& entry : entries) {
				lines.push_back(PatchFile::EntryLine(entry));
			}
			const int  pages = PatchFile::MakePage(lines, 1).pages;
			const auto want = PatchFile::ResolvePage(args.page, sameFile ? s.entriesPage : 0, pages);
			if (!want) {
				Print(std::format("DR: '{}' is not a page. Use 'dr list-entries [<file>] [<page>|next|prev]'.", args.page));
				return;
			}
			const auto page = PatchFile::MakePage(lines, *want);
			s.entriesPage = page.page;
			std::string out = std::format("DR: Entries in '{}' ({}):", name, entries.size());
			for (const auto& line : page.names) {
				out += "\n" + line;
			}
			if (page.pages > 1) {
				out += std::format("\nPage {} of {}. 'dr list-entries [<file>] next|prev|<page>'", page.page, page.pages);
			}
			out += "\nDR: Run 'dr toggle [<file>] --<N>--' to switch an entry on or off.";
			Print(out);
		}

		// dr toggle | entry-on | entry-off [<file>] --<N>--
		void ToggleEntry(std::string_view a_tail, std::optional<bool> a_on)
		{
			const auto  args = PatchFile::ParseEntryArgs(a_tail);
			std::string name;
			std::string text;
			if (!args.entry) {
				Print("DR: Which entry? Give its number from 'dr list-entries', e.g. 'dr toggle --5--' or 'dr toggle --2-- --5--'.");
				return;
			}
			if (!ResolveFile(args.hasFile, args.fileNumber, args.fileName, name, "dr toggle --2-- --5--") || !ReadPatch(name, text)) {
				return;
			}
			const auto result = PatchFile::SetEntry(text, static_cast<std::size_t>(std::max(*args.entry, 0)), a_on);
			if (!result.ok) {
				Print(std::format("DR: No entry number {} in '{}'. Run 'dr list-entries {}' to list them.", *args.entry, name, name));
				return;
			}
			if (result.changed) {
				const auto  path = Game::PatchDir() / (name + std::string(PatchFile::kSuffix));
				std::string error;
				if (!WriteAtomically(path, result.content, error)) {
					Print(std::format("DR: Could not write '{}': {}", path.string(), error));
					return;
				}
				SKSE::log::info("dr toggle: {} entry {} is now {}", name, *args.entry, result.nowOn ? "on" : "off");
			}
			Print(std::format("DR: Entry {} in '{}' is now {}. Run 'dr reload' and then 'dr replan all' for the change to take effect.", *args.entry, name,
				result.nowOn ? "on" : "off"));
		}

		void Toggle(std::string_view a_tail) { ToggleEntry(a_tail, std::nullopt); }
		void EntryOn(std::string_view a_tail) { ToggleEntry(a_tail, true); }
		void EntryOff(std::string_view a_tail) { ToggleEntry(a_tail, false); }

		// ---- 0.6: where the player is, and a door's data

		std::string PosText(const RE::NiPoint3& a_position)
		{
			return std::format("x:{};y:{};z:{}", PatchFile::Fixed2(a_position.x), PatchFile::Fixed2(a_position.y), PatchFile::Fixed2(a_position.z));
		}

		// Radians -> "x:..;y:..;z:.." in degrees; z as `player.getangle z` prints it (0 to 360).
		std::string AnglesText(const RE::NiPoint3& a_radians)
		{
			return std::format("x:{};y:{};z:{}", PatchFile::Fixed2(static_cast<double>(a_radians.x) * 180.0 / kPi),
				PatchFile::Fixed2(static_cast<double>(a_radians.y) * 180.0 / kPi), PatchFile::Fixed2(NormalizedDegrees(a_radians.z)));
		}

		// "<editor id> <0xID>~<plugin>"; just the token when there is no editor ID.
		std::string Describe(const RE::TESForm* a_form)
		{
			if (!a_form) {
				return "none";
			}
			const auto token = Game::FormToken(a_form);
			if (token.empty()) {
				return Game::Name(a_form);
			}
			const auto edid = Game::EditorId(a_form);
			return edid.empty() ? token : edid + " " + token;
		}

		std::string PlaceText(RE::TESObjectCELL* a_cell, RE::TESWorldSpace* a_world)
		{
			if (!a_cell && !a_world) {
				return "unknown";
			}
			return std::format("CELL {}; WRLD {}", a_cell ? Describe(a_cell) : "none", a_world ? Describe(a_world) : "none (interior)");
		}

		// The cell a reference is in; for an exterior reference the exterior cell at its position (persistent doors are filed in the
		// worldspace's persistent cell).
		RE::TESObjectCELL* CellOfRef(RE::TESObjectREFR* a_ref)
		{
			auto* cell = a_ref ? a_ref->GetParentCell() : nullptr;
			if (cell && !cell->IsInteriorCell()) {
				if (auto* world = a_ref->GetWorldspace(); world && cell == world->persistentCell) {
					if (auto* grid = Game::ExteriorCell(world, a_ref->GetPosition())) {
						return grid;
					}
				}
			}
			return cell;
		}

		// dr whereami
		void WhereAmI(std::string_view)
		{
			auto* player = Player();
			auto* cell = player ? player->GetParentCell() : nullptr;
			if (!cell) {
				Print("DR: The player isn't in a loaded cell.");
				return;
			}
			auto*      world = WorldOf(cell);
			const auto position = player->GetPosition();
			std::string text = world ? std::format("DR: WRLD: {} {}", Game::EditorId(world), Game::FormToken(world)) : std::string("DR: WRLD: none (interior)");
			text += std::format("\nDR: CELL: {} {}", Game::EditorId(cell), Game::FormToken(cell));
			text += std::format("\nDR: pos-x: {}; pos-y: {}; pos-z: {}", PatchFile::Fixed2(position.x), PatchFile::Fixed2(position.y), PatchFile::Fixed2(position.z));
			text += std::format("\nDR: rot-x: {}; rot-y: {}; rot-z: {}", PatchFile::Fixed2(static_cast<double>(player->GetAngleX()) * 180.0 / kPi),
				PatchFile::Fixed2(static_cast<double>(player->GetAngleY()) * 180.0 / kPi), PatchFile::Fixed2(NormalizedDegrees(player->GetAngleZ())));
			const auto hit = Placement::FindNavmeshTriangle(cell, position);
			if (hit.on) {
				const auto token = Game::FormToken(RE::TESForm::LookupByID(hit.mesh));
				const auto meshToken = token.empty() ? Game::TokenOfFormId(hit.mesh) : token;
				const auto winner = Game::WinnerOf(RE::TESForm::LookupByID(hit.mesh));
				text += std::format("\nDR: navm: yes, {}, triangle {}{}", meshToken, hit.triangle, winner.empty() ? std::string() : std::format(" (winner: {})", winner));
			} else {
				text += "\nDR: navm: no";
			}
			if (const auto* calendar = RE::Calendar::GetSingleton()) {
				text += "\nDR: time: " + PatchFile::FormatGameTime(calendar->GetHour(), calendar->GetDay(), calendar->GetMonth(), calendar->GetYear());
			}
			Print(text);
		}

		// What the engine's location builder and the loaded navmesh data say about a point: appended to a_lines.
		void NavmeshLines(std::vector<std::string>& a_lines, std::string_view a_label, const RE::NiPoint3& a_position, RE::TESObjectCELL* a_interior,
			RE::TESWorldSpace* a_world, RE::TESObjectCELL* a_cell)
		{
			const auto location = Hooks::ResolveLocation(a_position, a_interior, a_interior ? nullptr : a_world);
			if (!location.available) {
				a_lines.push_back(std::format("DR: {}: engine check not possible (no destination cell, or the planner functions don't match this game version)", a_label));
			} else if (!location.usable) {
				a_lines.push_back(std::format("DR: {}: the engine finds no navmesh there (the NPC planner would drop this door)", a_label));
			} else {
				const auto token = Game::TokenOfFormId(location.navmesh);
				std::string line = std::format("DR: {}: engine: navmesh {}, triangle {}", a_label, token.empty() ? std::format("{:08X}", location.navmesh) : token,
					location.triangle == 0xFFFF ? std::string("unknown") : std::to_string(location.triangle));
				if (auto* mesh = RE::TESForm::LookupByID<RE::NavMesh>(location.navmesh)) {
					const auto count = mesh->triangles.size();
					line += std::format(" (that navmesh has {} triangles; triangle {} {})", count, location.triangle,
						location.triangle < count ? "exists" : "DOES NOT EXIST");
				} else {
					line += " (that navmesh isn't in memory)";
				}
				a_lines.push_back(std::move(line));
			}
			const auto hit = Placement::FindNavmeshTriangle(a_cell, a_position);
			if (!hit.any) {
				a_lines.push_back(std::format("DR: {}: loaded data: no navmesh in memory there (destination not loaded)", a_label));
			} else if (!hit.on) {
				a_lines.push_back(std::format("DR: {}: loaded data: the point is not on a loaded navmesh triangle", a_label));
			} else {
				const auto token = Game::TokenOfFormId(hit.mesh);
				std::string line = std::format("DR: {}: loaded data: navmesh {}, triangle {} of {}", a_label, token.empty() ? std::format("{:08X}", hit.mesh) : token,
					hit.triangle, hit.triangleCount);
				if (location.usable) {
					line += (location.navmesh == hit.mesh && location.triangle == hit.triangle) ? " (same as the engine's)" : " (DIFFERS from the engine's)";
				}
				a_lines.push_back(std::move(line));
			}
		}

		// "<who>: navmesh X, triangle n (exists ...), portal door is this door: yes"
		std::string PortalText(std::string_view a_who, RE::TESObjectREFR* a_door)
		{
			const auto info = Placement::FindDoorPortal(CellOfRef(a_door), a_door);
			using Kind = Placement::PortalInfo::Kind;
			if (info.kind == Kind::kCellNotLoaded) {
				return std::format("DR: Door portal, {}: its cell isn't loaded (no navmesh data in memory)", a_who);
			}
			if (info.kind == Kind::kNone) {
				return std::format("DR: Door portal, {}: none of the {} loaded navmesh(es) of its cell has a door portal for it", a_who, info.meshes);
			}
			const auto token = Game::TokenOfFormId(info.mesh);
			const auto mesh = token.empty() ? std::format("{:08X}", info.mesh) : token;
			const auto exists = std::format("triangle {} {}: the navmesh has {} triangles", info.triangle, info.triangleExists ? "exists" : "DOES NOT EXIST", info.triangleCount);
			if (info.sameDoor) {
				return std::format("DR: Door portal, {}: navmesh {}, {}; the portal's door is this door: yes{}", a_who, mesh, exists, info.closedList ? " (found in closedDoors)" : "");
			}
			const auto other = info.unknownType ? std::string("a door of an unknown type") : std::format("door {}", [&] {
				const auto t = Game::TokenOfFormId(info.portalDoor);
				return t.empty() ? std::format("{:08X}", info.portalDoor) : t;
			}());
			return std::format("DR: Door portal, {}: no portal names this door; the nearest ({:.0f} units away) is in navmesh {}, {}, and belongs to {}", a_who,
				info.distance, mesh, exists, other);
		}

		// What a door's teleport data says, resolved: the counterpart and the cell and worldspace the door leads to.
		struct VanillaFar
		{
			RE::NiPointer<RE::TESObjectREFR> partner;
			RE::TESObjectCELL*               interior{ nullptr };
			RE::TESWorldSpace*               world{ nullptr };
			RE::TESObjectCELL*               cell{ nullptr };  // the exterior cell at the marker, or the interior
		};

		VanillaFar FarSideOf(RE::TESObjectREFR* a_door, const RE::DoorTeleportData& a_data)
		{
			VanillaFar side;
			side.partner = Game::LinkedDoor(a_door);
			if (!side.partner) {
				return side;
			}
			auto* cell = side.partner->GetParentCell();
			if (cell && cell->IsInteriorCell()) {
				side.interior = cell;
				side.cell = cell;
			} else {
				side.world = side.partner->GetWorldspace();
				side.cell = side.world ? Game::ExteriorCell(side.world, a_data.position) : cell;
			}
			return side;
		}

		// dr door-info [<door>]
		void DoorInfo(std::string_view a_tail)
		{
			bool       nothing = false;
			const auto door = PickDoor(a_tail, nothing, false);
			if (nothing) {
				if (!SaveDoorSpot()) {
					return;
				}
				Session::Get().capture = Session::Capture::kInfo;
				Print("DR: Door info: close the console and activate or walk through a door, or run 'dr cancel'.");
				return;
			}
			if (!door) {
				return;
			}
			if (!RE::TESForm::LookupByID<RE::TESObjectREFR>(door->id)) {
				Print(std::format("DR: Door {} isn't in memory (its cell isn't loaded).", door->token));
				return;
			}
			Print(DoorInfoText(door->id));
		}

		// dr tp-door-dest [<door>] [force]
		void TpDoorDest(std::string_view a_tail)
		{
			auto&      s = Session::Get();
			const auto rest = Trim(a_tail);
			const auto space = rest.find_last_of(" \t");
			const auto last = space == std::string_view::npos ? rest : rest.substr(space + 1);
			const bool force = EqualsNoCase(last, "force");
			const auto argument = force ? (space == std::string_view::npos ? std::string_view{} : Trim(rest.substr(0, space))) : rest;

			bool       nothing = false;
			const auto picked = PickDoor(argument, nothing);
			PickedDoor chosen;
			if (nothing) {
				if (!s.lastDoor) {
					Print("DR: Select a door (or walk through one first).");
					return;
				}
				chosen = { s.lastDoor->ref, s.lastDoor->token };
			} else if (picked) {
				chosen = *picked;
			} else {
				return;
			}
			auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(chosen.id);
			if (!door) {
				Print(std::format("DR: Door {} isn't in memory (its cell isn't loaded).", chosen.token));
				return;
			}
			auto* player = Player();
			if (!player || !player->GetParentCell()) {
				Print("DR: The player isn't in a loaded cell.");
				return;
			}

			// Where the door drops the player now: the active entry's destination, else the vanilla marker.
			RE::TESObjectCELL* interior = nullptr;
			RE::TESWorldSpace* world = nullptr;
			RE::NiPoint3       position;
			RE::NiPoint3       angle;
			bool               byRule = false;
			if (const auto decision = Game::Redirect(door, player)) {
				interior = decision->interior;
				world = decision->interior ? nullptr : decision->world;
				position = decision->position;
				angle = decision->angle;
				if (decision->compassDegrees) {
					angle.z = *decision->compassDegrees * kPi / 180.0f + (interior ? Game::NorthRotation(interior) : (world ? world->northRotation : 0.0f));
				}
				byRule = true;
			} else {
				const auto* extra = door->extraList.GetByType<RE::ExtraTeleport>();
				if (!extra || !extra->teleportData) {
					Print(std::format("DR: Door {} is not a load door: it leads nowhere.", chosen.token));
					return;
				}
				const auto side = FarSideOf(door, *extra->teleportData);
				if (!side.partner) {
					Print(std::format("DR: Door {} has no destination in memory (its counterpart door isn't loaded).", chosen.token));
					return;
				}
				interior = side.interior;
				world = side.world;
				position = extra->teleportData->position;
				angle = extra->teleportData->rotation;
			}
			auto* cell = interior ? interior : Game::ExteriorCell(world, position);
			if (!cell) {
				Print(std::format("DR: Door {} has no destination cell in memory.", chosen.token));
				return;
			}
			const auto back = CurrentSpot();
			if (!back) {
				Print("DR: The player isn't in a loaded cell.");
				return;
			}
			s.tpDoor = Session::TpDoor{ chosen.id, chosen.token, force, cell->GetFormID(), position, *back };
			MoveTo(player, cell, world, position, { angle.x, 0.0f, angle.z });
			Session::ExpectMoveFinish();
			Print(std::format("DR: Going to the arrival point of door {}{}.", chosen.token, byRule ? " (its DoorRedirect destination)" : ""));
		}

		// dr reload | dr reload <patch> | dr reload --<n>--
		void Reload(std::string_view a_tail)
		{
			Game::RefreshSettings();  // bEnableEditing and bTrace are read again
			Risk::Invalidate();       // 0.10: the risk scans are made again on the next use
			std::string name;
			if (!a_tail.empty() && !ResolvePatchName(a_tail, name)) {
				return;
			}
			const auto report = name.empty() ? Game::ReloadAll() : Game::ReloadPatch(name);
			if (report.notFound) {
				Print(std::format("DR: No patch file '{}'. Run 'dr list-patches' to list patch files", name));
				return;
			}
			if (report.refused) {
				for (const auto& error : report.errors) {
					Print("DR: " + error);
				}
				Print("DR: Reload refused: fix the errors above. The current settings are kept.");
				return;
			}
			for (const auto& gone : report.gone) {
				Print(std::format("DR: Patch file '{}' no longer exists; its entries are no longer used.", gone));
			}
			if (name.empty()) {
				Print(std::format("DR: Rules reloaded: {} door(s) redirected. See DoorRedirect.log for skipped entries. NPCs keep routes they already planned: run 'dr replan all' to make them plan again.",
					report.summary.doors));
			} else if (report.gone.empty()) {
				Print(std::format("DR: Patch '{}' reloaded: {} door(s) redirected.", name, report.fileDoors));
			}
			// 0.7: the door map and the checks run again; problems are said right here (the full list is 'dr check' and the log).
			if (const auto checks = Game::RunLoadChecks(); checks.result.problems > 0) {
				Print(Checks::NoticeText(checks.result.problems));
			}
		}

		// dr replan [all]: NPCs plan their routes again (a route is kept until the NPC plans again).
		void Replan(std::string_view a_tail)
		{
			const bool all = EqualsNoCase(a_tail, "all");
			if (!a_tail.empty() && !all) {
				Print(std::format("DR: Unknown option '{}'. Use 'all' or nothing.", a_tail));
				return;
			}
			if (all) {
				std::size_t count = 0;
				if (auto* lists = RE::ProcessLists::GetSingleton()) {
					for (auto& handle : lists->highActorHandles) {
						const auto actor = handle.get();
						if (!actor || actor->IsPlayerRef() || actor->IsDead()) {
							continue;
						}
						actor->EvaluatePackage(false, true);
						++count;
					}
				}
				Print(std::format("DR: {} NPC(s) will plan their routes again.", count));
				return;
			}
			const auto selected = RE::Console::GetSelectedRef();
			auto*      actor = selected ? selected->As<RE::Actor>() : nullptr;
			if (!actor || actor->IsPlayerRef()) {
				Print("DR: Select an NPC (or run 'dr replan all') to make NPCs plan their routes again.");
				return;
			}
			const char* shown = actor->GetDisplayFullName();
			const auto  who = std::format("{} (0x{:08X})", shown && *shown ? shown : "NPC", actor->GetFormID());
			if (actor->IsDead()) {
				Print(std::format("DR: {} is dead.", who));
				return;
			}
			actor->EvaluatePackage(false, true);
			Print(std::format("DR: {} will plan its route again.", who));
		}

		// ---- 0.7: editing switch, who, patch checks

		// dr enable-editing: editing on in memory only (the INI is not changed); dr reload keeps it.
		void EnableEditing(std::string_view)
		{
			if (Game::EditingFromIni()) {
				Print("DR: Editing is already on (bEnableEditing = 1 in DoorRedirect.ini).");
				return;
			}
			Game::ForceEditing(true);
			Print("DR: Editing is on until you quit the game (DoorRedirect.ini is not changed).");
		}

		// dr disable-editing: only when the INI itself says 0.
		void DisableEditing(std::string_view)
		{
			if (Game::EditingFromIni()) {
				Print("DR: Editing is on in DoorRedirect.ini (bEnableEditing = 1). Set it to 0 there and restart the game (or run 'dr reload') to turn it off.");
				return;
			}
			Game::ForceEditing(false);
			Print("DR: Editing is off.");
		}

		// dr set-who all|player|npcs: who the entry being built applies to.
		void SetWho(std::string_view a_tail)
		{
			auto&      s = Session::Get();
			const auto argument = Trim(a_tail);
			if (argument.empty()) {
				Print(std::format("DR: Who is '{}' for the entry being built. Use 'dr set-who all|player|npcs'.", Rules::Name(s.who)));
				return;
			}
			if (EqualsNoCase(argument, "all")) {
				s.who = Rules::Who::kAll;
			} else if (EqualsNoCase(argument, "player")) {
				s.who = Rules::Who::kPlayer;
			} else if (EqualsNoCase(argument, "npcs")) {
				s.who = Rules::Who::kNpcs;
			} else {
				Print(std::format("DR: '{}' is not valid. Use 'dr set-who all|player|npcs'.", argument));
				return;
			}
			Print(std::format("DR: Who set to '{}' ({}). 'dr write-patch' saves it with the entry; 'dr status' and 'dr print-dest' show it.", Rules::Name(s.who),
				s.who == Rules::Who::kAll ? "everyone" : (s.who == Rules::Who::kPlayer ? "only the player" : "only NPCs")));
		}

		// dr set-facing door-away|door-facing|<degrees>|<letter>|current: the heading of the entry being built. door-away / door-facing (optionally
		// :<door token>) are worked out on arrival; the rest are what `set-destination` records.
		void SetFacing(std::string_view a_tail)
		{
			auto&      s = Session::Get();
			const auto argument = Trim(a_tail);
			const char* usage = "Use 'dr set-facing door-away|door-facing|<degrees>|N|NE|E|SE|S|SW|W|NW|current'. door-away / door-facing can name the door: door-away:0x16072~Skyrim.esm.";
			if (!s.dest) {
				Print(std::format("DR: No destination has been registered yet. Run 'dr set-destination' first. {}", usage));
				return;
			}
			auto& d = *s.dest;
			if (argument.empty()) {
				Print(std::format("DR: Facing of the entry being built: {}. {}", d.facingText.empty() ? PatchFile::Fixed2(d.angleDegrees) + " degrees" : d.facingText, usage));
				return;
			}
			std::string what;
			if (const auto doorFacing = PatchFile::ParseDoorFacing(argument); doorFacing.isDoorFacing) {
				if (!doorFacing.value) {
					Print(std::format("DR: {}. {}", doorFacing.error, usage));
					return;
				}
				d.facingText = PatchFile::FormatDoorFacing(*doorFacing.value);
				what = std::format("{}: on arrival the player will face {} {}", d.facingText, doorFacing.value->away ? "away from" : "towards",
					doorFacing.value->door ? "that door" : "the nearest load door to the arrival point (within 1024 units; heading 0 if there is none)");
			} else if (EqualsNoCase(argument, "current")) {
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (!player) {
					Print("DR: The player isn't available.");
					return;
				}
				d.facingText.clear();
				d.angleDegrees = NormalizedDegrees(player->GetAngleZ());
				d.tiltDegrees = static_cast<double>(player->GetAngleX()) * 180.0 / kPi;
				what = std::format("{} degrees (your current heading), tilt {}", PatchFile::Fixed2(d.angleDegrees), PatchFile::Fixed2(d.tiltDegrees));
			} else if (const auto letter = PatchFile::ParseCompass(argument)) {
				d.facingText.clear();
				for (const auto* name : { "N", "NE", "E", "SE", "S", "SW", "W", "NW" }) {
					if (EqualsNoCase(argument, name)) {
						d.facingText = name;
					}
				}
				what = std::format("{} (compass letter: {} degrees on the player's compass, the cell's north rotation added on arrival)", d.facingText, PatchFile::Fixed2(*letter));
			} else {
				double      value = 0.0;
				const auto* end = argument.data() + argument.size();
				const auto  [stop, ec] = std::from_chars(argument.data(), end, value);
				if (ec != std::errc{} || stop != end || !std::isfinite(value)) {
					Print(std::format("DR: '{}' is not a heading. {}", argument, usage));
					return;
				}
				d.facingText.clear();
				d.angleDegrees = std::fmod(std::fmod(value, 360.0) + 360.0, 360.0);
				what = std::format("{} degrees", PatchFile::Fixed2(d.angleDegrees));
			}
			Print(std::format("DR: Facing for this entry: {}. 'dr write-patch' saves it with the entry; 'dr print-dest' shows it.", what));
		}

		// dr set-prompt [<text>]: the door prompt's text for the entry being built; no text = automatic (the destination's name).
		void SetPrompt(std::string_view a_tail)
		{
			auto&              s = Session::Get();
			std::string_view text = Trim(a_tail);
			if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
				text = Trim(text.substr(1, text.size() - 2));  // a pair of quotes around the whole text is not part of it
			}
			if (const auto error = PatchFile::PromptError(text); !error.empty()) {
				Print(std::format("DR: The prompt {}. Use 'dr set-prompt [<text>]'.", error));
				return;
			}
			if (text.empty()) {
				s.prompt.reset();
			} else {
				s.prompt = std::string(text);
			}
			Print(s.prompt ? std::format("DR: Prompt for this entry: \"{}\".", *s.prompt) : "DR: Prompt for this entry: automatic (the destination's name).");
		}

		// dr refresh-risks [<file>] [--<N>--]: the `; DR-RISK` lines above the entries are written again from today's rules.
		void RefreshRisks(std::string_view a_tail)
		{
			const auto  args = PatchFile::ParseEntryArgs(a_tail);
			std::string name;
			std::string text;
			if (!ResolveFile(args.hasFile, args.fileNumber, args.fileName, name, "dr refresh-risks --2--") || !ReadPatch(name, text)) {
				return;
			}
			const auto entries = PatchFile::ListEntries(text);
			if (args.entry && (*args.entry < 1 || static_cast<std::size_t>(*args.entry) > entries.size())) {
				Print(std::format("DR: No entry number {} in '{}'. Run 'dr list-entries {}' to list them.", *args.entry, name, name));
				return;
			}
			std::vector<PatchFile::RiskChange> changes;
			std::size_t                        unchanged = 0, notLoaded = 0, unreadable = 0;
			for (const auto& entry : entries) {
				if (args.entry && entry.number != static_cast<std::size_t>(*args.entry)) {
					continue;
				}
				const auto ref = entry.valid ? PatchFile::ParseFormRef(entry.door) : std::nullopt;
				if (!ref) {
					++unreadable;
					continue;
				}
				const auto id = Game::ResolveDoor(*ref);
				auto*      door = id ? RE::TESForm::LookupByID<RE::TESObjectREFR>(id) : nullptr;
				if (!door || !door->GetParentCell()) {
					++notLoaded;
					continue;
				}
				auto report = Risk::Evaluate(door);
				if (!entry.navmesh) {
					if (const auto dest = PatchFile::ParseFormRef(entry.destination)) {
						if (auto without = Game::InteriorWithoutExit(*dest)) {
							report.findings.push_back(Risks::NoWayOut(*without));
							Risks::Sort(report.findings);
						}
					}
				}
				auto lines = Risks::CommentLines(report.findings);
				if (PatchFile::RiskBlockAbove(text, entry.firstLine).lines == lines) {
					++unchanged;
				} else {
					changes.push_back({ entry.firstLine, std::move(lines) });
				}
			}
			if (!changes.empty()) {
				const auto  path = Game::PatchDir() / (name + std::string(PatchFile::kSuffix));
				std::string error;
				if (!WriteAtomically(path, PatchFile::SetRiskComments(text, changes), error)) {
					Print(std::format("DR: Could not write '{}': {}", path.string(), error));
					return;
				}
				SKSE::log::info("dr refresh-risks: {} entry/entries of {} rewritten", changes.size(), name);
				Game::LoadRules();  // the entries' line numbers moved
			}
			std::string out = std::format("DR: Risk comments in '{}': {} entr{} rewritten, {} already current", name, changes.size(), changes.size() == 1 ? "y" : "ies", unchanged);
			if (notLoaded) {
				out += std::format(", {} skipped because the door isn't in memory (go near it and run the command again)", notLoaded);
			}
			if (unreadable) {
				out += std::format(", {} skipped because the entry can't be read ('dr reload' says why)", unreadable);
			}
			Print(out + ".");
		}

		constexpr std::size_t kCheckLinesShown = 40;

		// dr check [<file>]: not an editing command.
		void CheckPatches(std::string_view a_tail)
		{
			std::string name;
			if (!a_tail.empty() && !ResolvePatchName(a_tail, name)) {
				return;
			}
			const auto report = Game::CheckPatches(name, true);
			if (!report.found) {
				Print(std::format("DR: Patch file '{}' is not loaded. Run 'dr list-patches' to list patch files, and 'dr reload' if it is new.", name));
				return;
			}
			std::string text = report.result.Summary();
			const auto  shown = std::min(report.result.lines.size(), kCheckLinesShown);
			for (std::size_t i = 0; i < shown; ++i) {
				text += "\n" + report.result.lines[i].text;
			}
			if (report.result.lines.size() > shown) {
				text += std::format("\nDR: ... and {} more line(s); see DoorRedirect.log.", report.result.lines.size() - shown);
				for (std::size_t i = shown; i < report.result.lines.size(); ++i) {
					SKSE::log::info("{}", report.result.lines[i].text);
				}
			}
			text += std::format("\nDR: Door map: {} load door(s) in memory, {} of them without a linked door in memory. The checks only see doors that are in memory.",
				report.mapDoors, report.mapUnresolved);
			Print(text);
		}

		void Status(std::string_view)
		{
			const auto& s = Session::Get();
			std::string text = std::format("DR: Patch file: {}", s.patch.empty() ? "none" : s.patch);
			text += std::format("\nDoor: {}", s.door ? s.door->token : "none");
			if (s.dest) {
				text += std::format("\nDestination: {} in CELL {}{}{}", DestCoords(*s.dest), s.dest->cellToken, s.dest->world ? " WRLD " : "", s.dest->worldToken);
			} else {
				text += "\nDestination: none";
			}
			text += std::format("\nWho: {}", Rules::Name(s.who));
			text += "\nPrompt: " + PromptShown(s.prompt);
			text += std::format("\nDoor capture armed: {}", s.capture == Session::Capture::kAdd ? "add-door" : (s.capture == Session::Capture::kCheck ? "conflict check" : (s.capture == Session::Capture::kInfo ? "door-info" : "no")));
			Print(text);
		}

		// ---- 0.11 plugin scanner (SCANNER_SPEC.md); none of these is an editing command

		// "<filter words> [<page>|next|prev]" -> filter, page argument
		std::pair<std::string, std::string> SplitPluginArgs(std::string_view a_tail)
		{
			a_tail = Trim(a_tail);
			const auto space = a_tail.find_last_of(" \t");
			const auto last = space == std::string_view::npos ? a_tail : a_tail.substr(space + 1);
			const bool page = EqualsNoCase(last, "next") || EqualsNoCase(last, "prev") ||
			                  (!last.empty() && last.size() <= 6 && std::ranges::all_of(last, [](char c) { return c >= '0' && c <= '9'; }));
			if (!page) {
				return { std::string(a_tail), {} };
			}
			return { std::string(space == std::string_view::npos ? std::string_view{} : Trim(a_tail.substr(0, space))), std::string(last) };
		}

		void ListPlugins(std::string_view a_tail)
		{
			auto&      s = Session::Get();
			const auto [filter, pageArgument] = SplitPluginArgs(a_tail);
			std::vector<std::string> names;
			std::vector<bool>        loaded;
			for (const auto& file : Scanner::ListData()) {
				if (filter.empty() || std::ranges::search(file.name, filter, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }).begin() != file.name.end()) {
					names.push_back(file.name);
					loaded.push_back(file.loaded);
				}
			}
			if (names.empty()) {
				s.pluginsListed.clear();
				s.pluginsPage = 0;
				Print(filter.empty() ? "DR: No plugin files in Data." : std::format("DR: No plugin file in Data has '{}' in its name.", filter));
				return;
			}
			const bool same = filter == s.pluginsFilter;
			const int  pages = PatchFile::MakePage(names, 1).pages;
			const auto want = PatchFile::ResolvePage(pageArgument, same ? s.pluginsPage : 1, pages);
			if (!want) {
				Print(std::format("DR: '{}' is not a page. Use 'dr list-plugins [<filter>] [<page>|next|prev]'.", pageArgument));
				return;
			}
			const auto page = PatchFile::MakePage(names, *want);
			s.pluginsListed = names;
			s.pluginsPage = page.page;
			s.pluginsFilter = filter;
			std::string text = "DR: Run 'dr scan-plugin --<line-number>--' to check a plugin against your patches and rate its load doors; 'dr scan-plugins' scans them all";
			for (std::size_t i = 0; i < page.names.size(); ++i) {
				const auto index = static_cast<std::size_t>(page.firstNumber - 1) + i;
				text += std::format("\n{}. {}        [{}]", page.firstNumber + static_cast<int>(i), page.names[i], loaded[index] ? "loaded" : "not loaded");
			}
			text += std::format("\nPage {} of {}. 'dr list-plugins [<filter>] next|prev|<page>'", page.page, page.pages);
			Print(text);
		}

		void ScanPlugin(std::string_view a_tail)
		{
			a_tail = Trim(a_tail);
			if (a_tail.empty()) {
				Print("DR: Which plugin? Use 'dr scan-plugin <file>' or 'dr scan-plugin --<n>--' (a line of 'dr list-plugins').");
				return;
			}
			std::string file(a_tail);
			if (const auto number = PatchFile::ParseListNumber(a_tail)) {
				const auto& listed = Session::Get().pluginsListed;
				if (*number < 1 || static_cast<std::size_t>(*number) > listed.size()) {
					Print(std::format("DR: No plugin number {}. Run 'dr list-plugins' to list the plugin files.", *number));
					return;
				}
				file = listed[static_cast<std::size_t>(*number - 1)];
			}
			Print(Scanner::StartOne(file));
		}

		void ScanPlugins(std::string_view a_tail)
		{
			a_tail = Trim(a_tail);
			Scanner::Which which = Scanner::Which::kAll;
			if (EqualsNoCase(a_tail, "unloaded")) {
				which = Scanner::Which::kUnloaded;
			} else if (EqualsNoCase(a_tail, "loaded")) {
				which = Scanner::Which::kLoaded;
			} else if (!a_tail.empty() && !EqualsNoCase(a_tail, "all")) {
				Print(std::format("DR: Unknown option '{}'. Use 'dr scan-plugins [all|unloaded|loaded]'.", a_tail));
				return;
			}
			Print(Scanner::StartAll(which));
		}

		void OpenReport(std::string_view)
		{
			const auto path = Scanner::LastReport();
			if (path.empty()) {
				Print("DR: No plugin scan report yet this session. Run 'dr scan-plugin <file>' or 'dr scan-plugins' first (reports are in Data\\DoorRedirect\\Reports).");
				return;
			}
			const auto result = reinterpret_cast<std::intptr_t>(ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
			if (result <= 32) {
				Print(std::format("DR: Could not open '{}' (Windows error {}).", path.string(), result));
				return;
			}
			Print(std::format("DR: Opened '{}' in your default editor.", path.filename().string()));
		}

		void CancelScan(std::string_view)
		{
			Print(Scanner::Cancel());
		}

		struct HelpLine
		{
			bool             editing;  // listed only while editing is turned on
			std::string_view text;
		};

		constexpr std::array kHelp{
			HelpLine{ true, "dr patch <name> | dr patch --<n>--   choose the patch file <name>_DOOR.ini (--<n>-- = line n of list-patches; a typed _DOOR or _DOOR.ini is dropped)" },
			HelpLine{ false, "dr list-patches [<page>|next|prev]   list the patch files in Data\\DoorRedirect, with the number of entries in each" },
			HelpLine{ false, "dr list-entries | entries [<file>] [<page>|next|prev]   list a patch file's entries, numbered, ON or OFF (<file> = <name> or --<n>--; default: the open patch)" },
			HelpLine{ true, "dr toggle | entry-toggle [<file>] --<N>--   switch entry N of a file on or off (N from list-entries); dr entry-on / dr entry-off set it" },
			HelpLine{ true, "dr add-door                          register the selected load door; with nothing selected, the next load door you use" },
			HelpLine{ false, "dr print-door                        show the registered door" },
			HelpLine{ true, "dr deregister-door | dereg-door      forget the door (run twice)" },
			HelpLine{ true, "dr tp-to-door                        go back to where you stood at 'dr add-door'" },
			HelpLine{ true, "dr set-destination | set-dest [force]   register where you stand as the destination" },
			HelpLine{ false, "dr navm-check                        is this position on a navmesh triangle" },
			HelpLine{ false, "dr print-dest                        show the registered destination" },
			HelpLine{ true, "dr dereg-destination | dereg-dest    forget the destination (run twice)" },
			HelpLine{ true, "dr tp-to-destination | tp-to-dest    go to the registered destination" },
			HelpLine{ false, "dr conflicts [<door>]               list the patch files with entries for a door (given, selected, or the next one you use)" },
			HelpLine{ false, "dr door-info | door [<door>]        what is known about a door: its data, where the game sends you, the navmesh there, its door portals, our entry, its risks (quests, scripts, triggers)" },
			HelpLine{ false, "dr tp-door-dest | tp-arrival [<door>] [force]   go to where a door drops you (given, selected or the last one you used); back again if unsafe" },
			HelpLine{ false, "dr whereami | where                 worldspace, cell, position, angles, navmesh triangle and the game's date and time" },
			HelpLine{ true, "dr open-file <name> | --<n>--         open a patch file in your default editor" },
			HelpLine{ true, "dr write-patch | patch-write | write [note]   append the door and destination to the patch file; it is saved to\n"
			                "                                     Data\\DoorRedirect\\<name>_DOOR.ini (dr adds _DOOR.ini itself, so give only <name>)" },
			HelpLine{ true, "dr cancel                            cancel door registration or conflict check, or (run twice) the whole patch" },
			HelpLine{ false, "dr reload [<name> | --<n>--]         re-read all rule files and settings, or one patch file (nothing changes if a file has an error)" },
			HelpLine{ false, "dr replan [all]                      make the selected NPC (or every loaded NPC) plan its route again. dr reload doesn't\n"
			                 "                                     change routes NPCs already planned; dr replan does" },
			HelpLine{ true, "dr set-who all|player|npcs            who the entry being built applies to (default all; written to the entry as who:<value>)" },
			HelpLine{ true, "dr set-facing door-away|door-facing|<degrees>|<letter>|current   the heading of the entry being built: perpendicular to the nearest door at\n"
			                "                                     the arrival point (away from it / towards it; door-away:<door> names the door), a heading, a compass letter, or yours now" },
			HelpLine{ true, "dr set-prompt [<text>]              the door prompt's text for the entry being built (no text = automatic: the destination's name; written as prompt:<text>)" },
			HelpLine{ false, "dr check [<file>]                    check the active entries (or every entry of one patch file) for problems: a last way into an interior removed, no door out, ...;\n"
			                 "                                     also sums up each door's risks and says when the '; DR-RISK' comments in the file are out of date" },
			HelpLine{ true, "dr refresh-risks [<file>] [--<N>--]   write the '; DR-RISK' comments above the entries again from today's rules (default: the open patch; all its entries, or entry N)" },
			HelpLine{ true, "dr enable-editing                    turn editing on until you quit the game (DoorRedirect.ini is not changed)" },
			HelpLine{ true, "dr disable-editing                   turn that off again (only if DoorRedirect.ini says bEnableEditing = 0)" },
			HelpLine{ false, "dr list-plugins [<filter>] [<page>|next|prev]   list the plugin files in Data (loaded or not), numbered; <filter> = part of a name" },
			HelpLine{ false, "dr scan-plugin <file> | --<n>--      check one plugin (loaded or not) against your patches and rate the load doors it adds or changes; writes a report" },
			HelpLine{ false, "dr scan-plugins [all|unloaded|loaded]   scan every plugin in Data (the five base game masters are skipped); one report, worst first" },
			HelpLine{ false, "dr open-report                       open the last scan report in your default editor" },
			HelpLine{ false, "dr cancel-scan                       stop a running plugin scan" },
			HelpLine{ false, "dr status                            show patch file, door, destination, who, capture armed" },
			HelpLine{ false, "dr help                              this list" },
		};

		void Help(std::string_view)
		{
			const bool editing = Game::EditingEnabled();
			std::string text = "DR: DoorRedirect commands:";
			for (const auto& line : kHelp) {
				if (!line.editing || editing) {
					text += "\n";
					text += line.text;
				}
			}
			if (!editing) {
				text += "\nEditing commands (patch, add-door, set-destination, write-patch, toggle ...) are off: set bEnableEditing = 1 in Data\\SKSE\\Plugins\\DoorRedirect.ini, then run 'dr reload'.";
			}
			Print(text);
		}

		struct Command
		{
			std::initializer_list<std::string_view> names;
			void (*run)(std::string_view);
			bool editing{ false };  // refused while bEnableEditing is 0
		};

		const std::array kCommands{
			Command{ { "patch" }, Patch, true },
			Command{ { "list-patches" }, ListPatches },
			Command{ { "list-entries", "entries" }, ListEntries },
			Command{ { "toggle", "entry-toggle" }, Toggle, true },
			Command{ { "entry-on" }, EntryOn, true },
			Command{ { "entry-off" }, EntryOff, true },
			Command{ { "add-door" }, AddDoor, true },
			Command{ { "print-door" }, PrintDoor },
			Command{ { "deregister-door", "dereg-door" }, DeregDoor, true },
			Command{ { "tp-to-door" }, TpToDoor, true },
			Command{ { "set-destination", "set-dest" }, Destination, true },
			Command{ { "navm-check" }, NavmCheck },
			Command{ { "print-dest" }, PrintDest },
			Command{ { "dereg-destination", "dereg-dest" }, DeregDest, true },
			Command{ { "tp-to-destination", "tp-to-dest" }, TpToDest, true },
			Command{ { "write-patch", "patch-write", "write" }, WritePatch, true },
			Command{ { "conflicts", "conflict", "check-conflict", "check-conflicts", "conflict-check", "conflict-checks" }, CheckConflicts },
			Command{ { "door-info", "door" }, DoorInfo },
			Command{ { "tp-door-dest", "tp-arrival" }, TpDoorDest },
			Command{ { "whereami", "where" }, WhereAmI },
			Command{ { "open-file" }, OpenFile, true },
			Command{ { "cancel" }, Cancel },  // a waiting capture can always be canceled; ending a patch is editing (checked inside)
			Command{ { "list-plugins" }, ListPlugins },
			Command{ { "scan-plugin" }, ScanPlugin },
			Command{ { "scan-plugins" }, ScanPlugins },
			Command{ { "open-report" }, OpenReport },
			Command{ { "cancel-scan" }, CancelScan },
			Command{ { "reload" }, Reload },
		Command{ { "check" }, CheckPatches },
		Command{ { "refresh-risks" }, RefreshRisks, true },
		Command{ { "set-who" }, SetWho, true },
		Command{ { "set-prompt" }, SetPrompt, true },
		Command{ { "set-facing" }, SetFacing, true },
		Command{ { "enable-editing" }, EnableEditing },
		Command{ { "disable-editing" }, DisableEditing },
			Command{ { "replan" }, Replan },
			Command{ { "status" }, Status },
			Command{ { "help" }, Help },
		};
	}

	void Print(std::string_view a_text)
	{
		auto* console = RE::ConsoleLog::GetSingleton();
		while (true) {
			const auto end = a_text.find('\n');
			const std::string line(a_text.substr(0, end));
			SKSE::log::info("{}", line);
			if (console) {
				console->Print("%s", line.c_str());
			}
			if (end == std::string_view::npos) {
				break;
			}
			a_text.remove_prefix(end + 1);
		}
	}

	void Notify(std::string_view a_text)
	{
		const std::string text(a_text);
		SKSE::log::info("notification: {}", text);
		RE::SendHUDMessage::ShowHUDMessage(text.c_str());
	}

	std::string DoorInfoText(RE::FormID a_door)
	{
		auto* door = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_door);
		if (!door) {
			return "DR: The door is no longer in memory.";
		}
		std::vector<std::string> lines;
		const auto               token = Game::FormToken(door);
		const auto*              extra = door->extraList.GetByType<RE::ExtraTeleport>();
		const auto*              data = extra ? extra->teleportData : nullptr;

		// The door itself.
		const auto edid = Game::EditorId(door);
		lines.push_back(std::format("DR: Door: {}; editor ID: {}; load door: {}", token.empty() ? Game::Name(door) : token, edid.empty() ? "(none known)" : edid,
			data ? "yes" : "no"));
		if (const auto* base = door->GetBaseObject()) {
			const char* name = base->GetName();
			lines.push_back(std::format("DR: Base form: {}{}", Describe(base), name && *name ? std::format(" \"{}\"", name) : std::string{}));
		}
		lines.push_back("DR: In: " + PlaceText(CellOfRef(door), door->GetWorldspace()));
		lines.push_back(std::format("DR: Position: {}; rotation (degrees): {}", PosText(door->GetPosition()), AnglesText(door->GetAngle())));

		// Where the game sends the player.
		if (!data) {
			lines.push_back("DR: Vanilla destination: none (this door has no teleport data)");
		} else {
			lines.push_back(std::format("DR: Vanilla destination: arrival marker {}; rotation (degrees): {}", PosText(data->position), AnglesText(data->rotation)));
			const auto side = FarSideOf(door, *data);
			if (!side.partner) {
				lines.push_back("DR: Counterpart door: not in memory, so the destination cell is not known (destination not loaded)");
			} else {
				const auto partnerEdid = Game::EditorId(side.partner.get());
				lines.push_back(std::format("DR: Counterpart door: {}; editor ID: {}; in {}", Describe(side.partner.get()), partnerEdid.empty() ? "(none known)" : partnerEdid,
					PlaceText(CellOfRef(side.partner.get()), side.partner->GetWorldspace())));
				lines.push_back("DR: Destination: " + PlaceText(side.cell, side.world));
				NavmeshLines(lines, "Navmesh at the arrival marker", data->position, side.interior, side.world, side.cell);
			}
		}

		// The navmesh door portals of the door and its counterpart.
		lines.push_back(PortalText("this door", door));
		if (data) {
			if (const auto partner = Game::LinkedDoor(door)) {
				lines.push_back(PortalText("counterpart", partner.get()));
			} else {
				lines.push_back("DR: Door portal, counterpart: the counterpart door isn't in memory");
			}
		}

		// DoorRedirect's own entry, and the NPC planner's view.
		if (const auto rule = Game::RuleFor(a_door)) {
			const auto& e = rule->entry;
			if (rule->nav) {
				// 0.8 Door-Navmesh: what the entry names, and what is known of it so far.
				const auto& n = *rule->nav;
				lines.push_back(std::format("DR: DoorRedirect: used entry {} {} {}; Door-Navmesh {}, placement {}, who {}", e.file, e.ini ? "line" : "rule", e.index,
					PatchFile::NavmeshFragment(n.mesh, n.triangle, n.winner), rule->placement, rule->who));
				if (n.point) {
					lines.push_back(std::format("DR: Door-Navmesh: resolved: the triangle's centroid is {} in {}", PosText(RE::NiPoint3{ (*n.point)[0], (*n.point)[1], (*n.point)[2] }),
						PlaceText(rule->interior, rule->world)));
				} else {
					lines.push_back(std::format("DR: Door-Navmesh: {}; the navigation data puts the navmesh near ({}, {}, {})", n.state, PatchFile::Fixed2(n.approx[0]),
						PatchFile::Fixed2(n.approx[1]), PatchFile::Fixed2(n.approx[2])));
				}
			} else {
				lines.push_back(std::format("DR: DoorRedirect: used entry {} {} {}; destination {} ({}, {}, {}), placement {}, who {}", e.file, e.ini ? "line" : "rule", e.index,
					PlaceText(rule->interior, rule->world), PatchFile::Fixed2(rule->position[0]), PatchFile::Fixed2(rule->position[1]), PatchFile::Fixed2(rule->position[2]),
					rule->placement, rule->who));
			}
			if (rule->pending && !rule->nav) {
				lines.push_back("DR: DoorRedirect: its destination cell hasn't loaded yet, so the door works normally for now (pending)");
			}
			if (!Game::PlannerHookWanted()) {
				lines.push_back("DR: Planner: the hook is off (bPlannerHook = 0): NPCs plan with the vanilla far side");
			} else if (const auto decision = Game::RedirectForPlanner(a_door, door->GetHandle().native_handle())) {
				std::vector<std::string> planner;
				NavmeshLines(planner, "Planner far side", decision->position, decision->interior, decision->interior ? nullptr : decision->world,
					decision->interior ? decision->interior : Game::ExteriorCell(decision->world, decision->position));
				lines.push_back(std::format("DR: Planner: the hooked far side is {} at {}", PlaceText(decision->interior, decision->interior ? nullptr : decision->world), PosText(decision->position)));
				lines.insert(lines.end(), planner.begin(), planner.end());
			} else {
				lines.push_back("DR: Planner: this entry doesn't change NPC routes now (who is player, the destination is still pending, or the door state refuses it): the vanilla far side");
			}

			// 0.7b: the prompt the player sees, and the coarse search (travel-time and route estimates).
			if (!Game::PromptHookWanted()) {
				lines.push_back("DR: Prompt: the hook is off (bPromptHook = 0): the game's own destination name");
			} else if (!Hooks::PromptHookInstalled()) {
				lines.push_back("DR: Prompt: the hook is not installed (see DoorRedirect.log): the game's own destination name");
			} else if (const auto prompt = Game::PromptFor(door)) {
				lines.push_back(std::format("DR: Prompt: the player sees \"{}\" ({})", prompt->text,
					prompt->custom ? "the entry's prompt:<text>" : "automatic: the destination's name"));
			} else {
				lines.push_back("DR: Prompt: the game's own destination name (the entry is for NPCs only, its destination is still pending, the door state refuses it, or the destination has no name)");
			}
			if (!Game::CoarseSearchHookWanted()) {
				lines.push_back("DR: Coarse search: the hook is off (bCoarseSearchHook = 0): travel-time and route estimates use the vanilla destination");
			} else if (!Hooks::CoarseSearchHookInstalled()) {
				lines.push_back("DR: Coarse search: the hook is not installed (see DoorRedirect.log): travel-time and route estimates use the vanilla destination");
			} else if (const auto decision = Game::RedirectForSearch(door)) {
				lines.push_back(std::format("DR: Coarse search: travel-time and route estimates use {} at {}", PlaceText(decision->interior, decision->interior ? nullptr : decision->world),
					PosText(decision->position)));
			} else {
				lines.push_back("DR: Coarse search: this entry doesn't change travel-time and route estimates now (who is player, the destination is still pending, or the door state refuses it)");
			}
		} else {
			lines.push_back("DR: DoorRedirect: no rule for this door");
		}

		// 0.10: what a redirect of this door could break (RISK_SPEC.md).
		lines.push_back(Risk::Text(Risk::Evaluate(door)));

		std::string text;
		for (const auto& line : lines) {
			text += (text.empty() ? "" : "\n") + line;
		}
		return text;
	}

	std::string RiskWarningText(RE::TESObjectREFR* a_door)
	{
		return a_door ? Risks::WarningText(Risks::Count(Risk::Evaluate(a_door).findings)) : std::string{};
	}

	void FinishTpDoorDest()
	{
		auto& s = Session::Get();
		if (!s.tpDoor) {
			return;
		}
		const auto tp = *s.tpDoor;
		s.tpDoor.reset();
		auto* player = Player();
		auto* cell = player ? player->GetParentCell() : nullptr;
		if (!cell) {
			Print("DR: The player isn't in a loaded cell.");
			return;
		}
		const auto check = Placement::CheckSpot(player, cell, tp.target);
		if (check.safe || tp.force) {
			if (check.floorZ) {
				player->SetPosition(check.feet, true);
			}
			const auto  at = check.floorZ ? check.feet : tp.target;
			std::string text;
			if (check.safe) {
				text = std::format("DR: At the arrival point of door {}: {} (on navmesh, triangle {}).", tp.token, PosText(at), check.navmesh.triangle);
			} else {
				text = std::format("DR: At the arrival point of door {}: {} (not safe: {}; forced).", tp.token, PosText(at), check.reason);
			}
			Print(text);
			Session::Notice(text);
			return;
		}
		// Not safe: back to where the player was; the message is shown when that move has finished.
		const auto text = std::format("DR: The arrival point of door {} is not safe ({}). Run 'dr tp-door-dest force' to go anyway.", tp.token, check.reason);
		TeleportPlayer(tp.back.cell, tp.back.world, tp.back.position, tp.back.angleX, tp.back.angleZ);
		s.arrivalText = text;
		s.arrivalNotice = text;
		Session::ExpectMoveFinish();
	}

	void Handle(std::string_view a_tail)
	{
		std::string_view rest;
		const auto       sub = FirstWord(a_tail, rest);

		// "Run again" only counts for the very next command.
		g_previous = std::exchange(Session::Get().confirm, Confirm::kNone);
		if (g_previous != Confirm::kTooHigh) {
			Session::Get().tooHigh.reset();
		}

		if (sub.empty()) {
			Help(rest);
			return;
		}
		for (const auto& command : kCommands) {
			if (std::ranges::any_of(command.names, [&](std::string_view n) { return EqualsNoCase(n, sub); })) {
				if (command.editing && !Game::EditingEnabled()) {
					Print(kEditingOff);
					return;
				}
				command.run(rest);
				return;
			}
		}
		Print(std::format("DR: Unknown command '{}'. Run 'dr help' for the commands.", sub));
	}
}
