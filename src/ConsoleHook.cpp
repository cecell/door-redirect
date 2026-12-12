#include "Console.h"

// The console passes a line through the game's parser first, which rejects text it doesn't know. So `dr ...` is
// read from the raw line in a hook on the console's call to Script::CompileAndRun (the same hook jump-to and
// disable-npc use; see docs/LESSONS_LEARNED.md "The console parser rejects text before a command sees it").
namespace Console
{
	namespace
	{
		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() &&
			       std::ranges::equal(a_lhs, a_rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		// True if the line was `dr ...` and has been handled.
		bool TryHandle(std::string_view a_line)
		{
			const auto start = a_line.find_first_not_of(" \t");
			if (start == std::string_view::npos) {
				return false;
			}
			a_line.remove_prefix(start);
			const auto end = a_line.find_first_of(" \t");
			if (!EqualsNoCase(a_line.substr(0, end), "dr")) {
				return false;
			}
			Handle(end == std::string_view::npos ? std::string_view{} : a_line.substr(end));
			return true;
		}

		struct CompileAndRunHook
		{
			static void thunk(RE::Script* a_script, RE::ScriptCompiler* a_compiler, RE::COMPILER_NAME a_name, RE::TESObjectREFR* a_targetRef)
			{
				if (a_script && TryHandle(a_script->GetCommand())) {
					return;
				}
				func(a_script, a_compiler, a_name, a_targetRef);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		std::uintptr_t CompileAndRunAddress()
		{
			// Script::CompileAndRun was renumbered in 1.6.1130 (same rule CommonLib uses in Script.cpp).
			const auto ae = REL::Module::get().version() >= SKSE::RUNTIME_SSE_1_6_1130 ? 441582 : 21890;
			return REL::Relocation<std::uintptr_t>{ REL::RelocationID(21416, ae) }.address();
		}
	}

	bool InstallHook()
	{
		// The console's call to Script::CompileAndRun (SE 1.5.97 / AE incl. 1.6.1170; jump-to checks the call target the same way).
		const REL::Relocation<std::uintptr_t> site{ REL::RelocationID(52065, 52952), REL::Relocate(0xE2, 0x52) };
		const auto*                           bytes = reinterpret_cast<const std::uint8_t*>(site.address());
		if (bytes[0] != 0xE8) {
			SKSE::log::error("Console hook not installed: expected a call at {:X}, found byte {:02X}", site.address(), bytes[0]);
			return false;
		}
		std::int32_t displacement;
		std::memcpy(&displacement, bytes + 1, sizeof(displacement));
		const auto target = site.address() + 5 + static_cast<std::intptr_t>(displacement);

		// Either the game's CompileAndRun, or another mod's hook of it (outside the game's code).
		const auto text = REL::Module::get().segment(REL::Segment::textx);
		const bool inGame = target >= text.address() && target < text.address() + text.size();
		if (target != CompileAndRunAddress() && inGame) {
			SKSE::log::error("Console hook not installed: the call at {:X} goes to {:X}, not Script::CompileAndRun ({:X})", site.address(), target,
				CompileAndRunAddress());
			return false;
		}
		CompileAndRunHook::func = SKSE::GetTrampoline().write_call<5>(site.address(), CompileAndRunHook::thunk);  // trampoline sized in Hooks::Install
		SKSE::log::info("Console hook installed for 'dr' ({})", target == CompileAndRunAddress() ? "verified Script::CompileAndRun" : "chained after another mod's hook");
		return true;
	}
}
