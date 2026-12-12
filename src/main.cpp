#include "Console.h"
#include "Game.h"
#include "Hooks.h"
#include "Placement.h"
#include "Session.h"

namespace
{
	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (a_msg->type == SKSE::MessagingInterface::kPostPostLoad) {
			Console::InstallHook();  // after Console Command Extender (kPostLoad), so `dr` lines reach us first
		} else if (a_msg->type == SKSE::MessagingInterface::kDataLoaded) {
			Game::LoadRules();  // the load order is known now; conditions are checked on every load of the rules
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
	SKSE::log::info("DoorRedirect v" PLUGIN_VERSION_STRING " loaded, game version {}", REL::Module::get().version().string());
	Hooks::Install();

	if (!SKSE::GetMessagingInterface()->RegisterListener(OnMessage)) {
		SKSE::log::critical("Failed to register the SKSE message listener");
		return false;
	}
	return true;
}
