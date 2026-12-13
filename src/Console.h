#pragma once

// The `dr` console command (spec: PATCH_SPEC.md; user's docs: README.md).
namespace Console
{
	// The console, one line per '\n'-separated line (also written to the log).
	void Print(std::string_view a_text);

	// A HUD notification (also written to the log).
	void Notify(std::string_view a_text);

	// Runs `dr <a_tail>` (a_tail = everything after "dr", raw).
	void Handle(std::string_view a_tail);

	// `dr door-info` for the door with this form ID: the lines to print (each starts with "DR: "). Used right away for a given or
	// selected door, and by the walk-through capture once the player is back at the spot.
	std::string DoorInfoText(RE::FormID a_door);

	// 0.10: the warning line `dr add-door` adds after its success text ("DR: Warning: this door has 3 risk(s) (1 high). ..."), empty when the door has
	// no high or medium risk. Evaluates the risk rules (Risk.h): main thread, the door in memory.
	std::string RiskWarningText(RE::TESObjectREFR* a_door);

	// End of a player move: completes a waiting `dr tp-door-dest` (fixes z to the floor, checks the spot, or goes back).
	void FinishTpDoorDest();

	// Hooks the console's call to Script::CompileAndRun so `dr ...` lines reach Handle. Call at kPostPostLoad.
	bool InstallHook();
}
