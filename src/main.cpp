#include "Console.h"
#include "Game.h"
#include "GameSupport.h"
#include "Hooks.h"
#include "Placement.h"
#include "Session.h"

namespace
{
	// False on any game version other than the supported ones (GameSupport.h): then nothing is hooked and nothing reads the engine.
	bool g_supported = false;
	std::string g_unsupportedNotice;
	bool        g_noticeShown = false;

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!g_supported) {
			// Only the loading-menu listener (to time the notification) and the notification itself, once, after the first save loads.
			if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
				Session::Install();
			} else if (a_msg->type == SKSE::MessagingInterface::kPostLoadGame && !g_noticeShown) {
				g_noticeShown = true;
				Session::Notice(g_unsupportedNotice);
			}
			return;
		}
		if (a_msg->type == SKSE::MessagingInterface::kPostPostLoad) {
			Console::InstallHook();  // after Console Command Extender (kPostLoad), so `dr` lines reach us first
		} else if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
			Game::LoadRules();  // the load order is known now; conditions are checked on every load of the rules
			if (const auto checks = Game::RunLoadChecks(); checks.result.problems > 0) {
				Session::SetStartupNotice(Checks::NoticeText(checks.result.problems));  // shown once, after the first save loads
			}
			Game::InstallCellEvents();
			Placement::Install();
			Session::Install();
		} else if (a_msg->type == SKSE::MessagingInterface::kPostLoadGame) {
			Session::OnPostLoad();
		} else if (a_msg->type == SKSE::MessagingInterface::kPreLoadGame || a_msg->type == SKSE::MessagingInterface::kNewGame) {
			Placement::Reset();
			Session::OnLoad();  // the patch session itself (patch name, door, destination) survives
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	// CommonLib opens Documents\My Games\Skyrim Special Edition\SKSE\DoorRedirect.log itself.
	SKSE::Init(a_skse);
	const auto                 running = REL::Module::get().version();
	const GameSupport::Version version{ running.major(), running.minor(), running.patch(), running.build() };
	SKSE::log::info("DoorRedirect v" PLUGIN_VERSION_STRING " loaded, game version {}", running.string());

	g_supported = GameSupport::IsSupported(version);
	if (g_supported) {
		Hooks::Install();
	} else {
		g_unsupportedNotice = GameSupport::UnsupportedNotice(version);
		SKSE::log::error("Game version {} is not supported (supported: {}): no hooks installed, doors stay vanilla. The player gets one notification after a save loads.",
			GameSupport::VersionText(version), GameSupport::SupportedText());
	}

	if (!SKSE::GetMessagingInterface()->RegisterListener(OnMessage)) {
		SKSE::log::critical("Failed to register the SKSE message listener");
		return false;
	}
	return true;
}
