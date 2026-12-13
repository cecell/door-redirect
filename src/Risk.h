#pragma once

#include "Risks.h"

// 0.10 risk checks, the game side (RISK_SPEC.md): reads the quests, scripts, triggers and locations around a load door and turns them
// into Risks::Finding. Everything here reads game state (quests, the Papyrus VM, the story manager, forms): MAIN THREAD ONLY (console
// commands and the player's door hook already run there).
namespace Risk
{
	struct Report
	{
		std::vector<Risks::Finding> findings;  // sorted: high first
		std::vector<std::string>    notes;     // what could not be checked, and why ("DR: ..." text without the prefix)
		std::string                 scanLine;  // one line about the scans, empty after the first use
	};

	// All twelve rules for one load door that is in memory. The heavy scans (quest aliases, quest script properties, the story manager,
	// crime factions, packages) run once on first use and are kept; `dr reload` (Invalidate) drops them.
	Report Evaluate(RE::TESObjectREFR* a_door);

	void Invalidate();

	// The "Risks" part of `dr door-info`: lines that start with "DR: " (joined by '\n').
	std::string Text(const Report& a_report);

	// The comment lines `dr write-patch` and `dr refresh-risks` put above an entry.
	std::vector<std::string> CommentLines(const Report& a_report);
}
