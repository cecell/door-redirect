#include "Session.h"

#include "Console.h"

#include <thread>

namespace Session
{
	namespace
	{
		State g_state;

		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() &&
			       std::ranges::equal(a_lhs, a_rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		// ---- the reminder after loading a save

		std::atomic<bool> g_reminderPending{ false };
		std::optional<std::string> g_startupNotice;  // 0.7: set at kDataLoaded, shown by OnPostLoad

		void ShowReminder()
		{
			if (!g_reminderPending.exchange(false)) {
				return;
			}
			const auto& s = g_state;
			if (s.patch.empty()) {
				return;
			}
			std::string text = std::format("DR: Patch '{}' is still open (door: {}, destination: {}). Run 'dr status' to see it or 'dr cancel' to end it.",
				s.patch, s.door ? s.door->token : "none", s.dest ? "set" : "none");
			if (s.patchFileExisted && !std::filesystem::exists(Game::PatchDir() / (s.patch + std::string(PatchFile::kSuffix)))) {
				text += std::format(" The patch file '{}{}' no longer exists; 'dr write-patch' will create it again.", s.patch, PatchFile::kSuffix);
			}
			Console::Print(text);
			Console::Notify(text);
		}

		// Shown from the main thread a moment after the loading screen has closed, so the HUD is up and it is seen.
		void ShowReminderLater(std::chrono::milliseconds a_delay)
		{
			std::thread([a_delay] {
				std::this_thread::sleep_for(a_delay);
				SKSE::GetTaskInterface()->AddTask(ShowReminder);
			}).detach();
		}

		// ---- the notification after an armed capture
		// PositionPlayerEvent kFinish comes while the loading screen is still up, where a HUD message is never seen.
		// So the notification is held until the LoadingMenu has closed, then shown from the main thread after a short delay.

		std::optional<std::string> g_notice;
		bool                       g_noticeWaitsForMenu{ false };  // main thread only
		std::atomic<unsigned>      g_noticeGeneration{ 0 };
		std::atomic<unsigned>      g_finishSerial{ 0 };  // counts the player moves that have finished

		void ShowNotice(unsigned a_generation)
		{
			if (a_generation != g_noticeGeneration.load() || !g_notice) {
				return;  // shown already, or replaced or dropped since
			}
			const auto text = std::move(*g_notice);
			g_notice.reset();
			g_noticeWaitsForMenu = false;
			Console::Notify(text);
		}

		void ShowNoticeLater(std::chrono::milliseconds a_delay)
		{
			const auto generation = g_noticeGeneration.load();
			std::thread([a_delay, generation] {
				std::this_thread::sleep_for(a_delay);
				SKSE::GetTaskInterface()->AddTask([generation] { ShowNotice(generation); });
			}).detach();
		}

		class MenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event && !a_event->opening && a_event->menuName == RE::LoadingMenu::MENU_NAME) {
					if (g_reminderPending.load()) {
						ShowReminderLater(std::chrono::milliseconds(2500));
					}
					if (g_noticeWaitsForMenu && g_notice) {
						g_noticeWaitsForMenu = false;
						ShowNoticeLater(std::chrono::milliseconds(2500));
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		};
	}

	State& Get()
	{
		return g_state;
	}

	void Install()
	{
		static MenuSink sink;
		if (auto* ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(&sink);
		}
	}

	void SetStartupNotice(std::string a_text)
	{
		g_startupNotice = std::move(a_text);
	}

	void OnPostLoad()
	{
		if (g_startupNotice) {
			auto text = std::move(*g_startupNotice);
			g_startupNotice.reset();
			Notice(std::move(text));
		}
		if (g_state.patch.empty()) {
			return;
		}
		g_reminderPending = true;
		// If the loading menu's close is somehow never seen, show it anyway.
		ShowReminderLater(std::chrono::seconds(30));
	}

	std::string PluginOf(const std::string& a_token)
	{
		const auto tilde = a_token.find('~');
		return tilde == std::string::npos ? std::string{} : a_token.substr(tilde + 1);
	}

	std::string IdOf(const std::string& a_token)
	{
		return a_token.substr(0, a_token.find('~'));
	}

	std::string DoorSuccessText(const std::string& a_token)
	{
		return std::format("DR: Door {} registered. Move to destination position and run 'dr set-destination' or 'dr help' for more options.", a_token);
	}

	void RegisterDoor(RE::TESObjectREFR* a_door, const std::string& a_token)
	{
		g_state.door = DoorReg{ a_door->GetFormID(), a_token };
		g_state.capture = Capture::kNone;
	}

	std::string EntriesText(RE::FormID a_door)
	{
		if (g_state.patch.empty()) {
			return {};
		}
		const auto n = Game::EntriesInPatch(g_state.patch, a_door);
		if (n == 0) {
			return {};
		}
		return n == 1 ? "DR: There is already 1 entry for this door. New entries will be appended to the patch file."
					  : std::format("DR: There are already {} entries for this door. New entries will be appended to the patch file.", n);
	}

	std::string NearbyText()
	{
		if (!g_state.door || !g_state.dest) {
			return {};
		}
		const auto&  d = *g_state.dest;
		const auto   hits = Game::NearbyDestinations(g_state.door->ref, d.world ? d.world : d.cell,
			{ static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z) });
		std::string text;
		for (const auto& hit : hits) {
			if (!text.empty()) {
				text += '\n';
			}
			text += std::format("DR: *An entry for this door already exists with a destination within {} units of this one.* See line# {}",
				static_cast<long>(std::lround(hit.distance)), hit.line);
			if (!EqualsNoCase(hit.patch, g_state.patch)) {
				text += std::format(" in '{}'", hit.patch);
			}
		}
		return text;
	}

	std::string ConflictText(const std::string& a_token, const std::vector<Game::FileCount>& a_files)
	{
		if (a_files.empty()) {
			return std::format("DR: No patch file has entries for door {}.", a_token);
		}
		std::string text = std::format("DR: Patch files with entries for door {}:", a_token);
		for (const auto& file : a_files) {
			text += std::format("\n{} - {}", file.count, file.patch);
		}
		return text;
	}

	std::optional<Game::Decision> CaptureDoor(RE::TESObjectREFR* a_door)
	{
		if (g_state.capture == Capture::kNone || !a_door) {
			return std::nullopt;
		}
		if (!g_state.doorSpot) {
			g_state.capture = Capture::kNone;  // can't happen (arming saves the spot), but never leave a move unanswerable
			return std::nullopt;
		}
		const auto token = Game::FormToken(a_door);
		if (token.empty()) {
			Console::Notify("DR: This door has no plugin file (it was created in game), so it can't be used. The door works normally.");
			return std::nullopt;
		}
		const auto& spot = *g_state.doorSpot;
		auto*       cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(spot.cell);
		auto*       world = spot.world ? RE::TESForm::LookupByID<RE::TESWorldSpace>(spot.world) : nullptr;
		if (!cell || (!cell->IsInteriorCell() && !world)) {
			Console::Notify("DR: The saved door position is no longer available. Run the command again. The door works normally.");
			g_state.capture = Capture::kNone;
			return std::nullopt;
		}

		const auto mode = g_state.capture;
		g_state.capture = Capture::kNone;
		if (mode == Capture::kInfo) {
			g_state.arrivalInfoDoor = a_door->GetFormID();  // printed when the move has finished (Console::DoorInfoText)
			g_state.arrivalNotice = std::format("DR: Info for door {} is in the console.", token);
		} else if (mode == Capture::kAdd) {
			RegisterDoor(a_door, token);
			auto text = DoorSuccessText(token);
			g_state.arrivalNotice = text;
			for (const auto& extra : { EntriesText(a_door->GetFormID()), NearbyText(), Console::RiskWarningText(a_door) }) {
				if (!extra.empty()) {
					text += "\n" + extra;
				}
			}
			g_state.arrivalText = text;
		} else {
			const auto files = Game::FilesWithEntries(a_door->GetFormID());
			g_state.arrivalText = ConflictText(token, files);
			g_state.arrivalNotice = std::format("DR: {} patch file(s) have entries for door {}. See the console.", files.size(), token);
		}

		auto rule = std::make_shared<Rules::Rule>();
		rule->file = "dr capture";
		rule->name = "armed door capture";
		rule->placement = Rules::Placement::kExact;
		Game::Decision decision;
		decision.rule = rule;
		decision.interior = cell->IsInteriorCell() ? cell : nullptr;
		decision.world = cell->IsInteriorCell() ? nullptr : world;
		decision.position = spot.position;
		decision.angle = { spot.angleX, 0.0f, spot.angleZ };
		decision.applyFacing = true;
		SKSE::log::info("dr capture ({}): door {}; the player goes back to the saved position instead", mode == Capture::kAdd ? "add-door" : (mode == Capture::kInfo ? "door-info" : "conflicts"), token);
		return decision;
	}

	void Notice(std::string a_text)
	{
		++g_noticeGeneration;
		g_notice = std::move(a_text);
		auto* ui = RE::UI::GetSingleton();
		if (ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
			// Wait for the loading screen to close (see the MenuSink). If that is never seen, show it anyway.
			g_noticeWaitsForMenu = true;
			ShowNoticeLater(std::chrono::seconds(30));
		} else {
			g_noticeWaitsForMenu = false;
			ShowNoticeLater(std::chrono::milliseconds(2500));
		}
	}

	void OnPlayerMoveFinished()
	{
		++g_finishSerial;
		if (g_state.arrivalInfoDoor) {
			const auto door = *g_state.arrivalInfoDoor;
			g_state.arrivalInfoDoor.reset();
			g_state.arrivalText = Console::DoorInfoText(door);
		}
		if (g_state.arrivalText) {
			Console::Print(*g_state.arrivalText);
			g_state.arrivalText.reset();
			if (g_state.arrivalNotice) {
				auto text = std::move(*g_state.arrivalNotice);
				g_state.arrivalNotice.reset();
				Notice(std::move(text));
			}
		}
		Console::FinishTpDoorDest();  // after the above: it may start another move and leave a result for that move's end
	}

	void NoteDoorUse(RE::TESObjectREFR* a_door)
	{
		if (!a_door) {
			return;
		}
		if (auto token = Game::FormToken(a_door); !token.empty()) {
			g_state.lastDoor = LastDoor{ a_door->GetFormID(), std::move(token) };
		}
	}

	void ExpectMoveFinish()
	{
		const auto serial = g_finishSerial.load();
		std::thread([serial] {
			for (int i = 0; i < 60; ++i) {  // up to 30 s
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
				if (g_finishSerial.load() != serial) {
					return;  // the real event came
				}
				if (i < 5) {
					continue;  // give it 3 s
				}
				auto done = std::make_shared<std::atomic<bool>>(false);
				SKSE::GetTaskInterface()->AddTask([serial, done] {
					auto* ui = RE::UI::GetSingleton();
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (g_finishSerial.load() != serial) {
						*done = true;
						return;
					}
					if ((ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) || !player || !player->GetParentCell() || !player->Is3DLoaded()) {
						return;
					}
					*done = true;
					SKSE::log::info("dr: no end-of-move event was seen; treating the player's move as finished");
					OnPlayerMoveFinished();
				});
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
				if (done->load()) {
					return;
				}
			}
		}).detach();
	}

	void OnLoad()
	{
		g_state.arrivalText.reset();
		g_state.arrivalNotice.reset();
		g_state.arrivalInfoDoor.reset();
		g_state.tpDoor.reset();
		g_notice.reset();
		g_noticeWaitsForMenu = false;
		++g_noticeGeneration;
		g_reminderPending = false;
	}
}
