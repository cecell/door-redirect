#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// 0.10 risk checks (spec: RISK_SPEC.md; research: docs/research/risky-doors.md). What a redirect can break at a vanilla (or modded) load
// door: quests, scripts, triggers. This file is the game-free part: the findings and their severities, the `; DR-RISK` comment lines
// that go into patch files, the script-name noise filters, the wording of every finding, and the vanilla fallback table. Risk.cpp
// reads the game and fills the findings in.
namespace Risks
{
	enum class Severity
	{
		kLow,
		kMedium,
		kHigh
	};

	std::string_view              Name(Severity a_severity);  // "low", "medium", "high"
	std::optional<Severity>       ParseSeverity(std::string_view a_text);

	// The twelve rules, in the order the spec ranks them (the order findings of one severity are listed in).
	inline constexpr std::array kRules{
		std::string_view("alias-forced"),   std::string_view("door-script"),     std::string_view("quest-property"),
		std::string_view("dest-watched-location"), std::string_view("trigger-near"),  std::string_view("arrival-side"),
		std::string_view("jail-wait-marker"), std::string_view("linked-ref-user"), std::string_view("package-target"),
		std::string_view("state-gated"),    std::string_view("origin-watched"),  std::string_view("location-property"),
	};
	inline constexpr std::string_view kRulesRange = "rules 1-12";

	// 0-based rank of a rule name (kRules.size() for an unknown name).
	std::size_t RuleRank(std::string_view a_rule);

	// Rules whose result depends on the destination (or the arrival side) being known and loaded: a patch file's comments for them can
	// differ from what is found later without the load order having changed, so `dr check` does not compare them.
	bool IsDestinationRule(std::string_view a_rule);

	struct Finding
	{
		Severity    severity{ Severity::kLow };
		std::string rule;  // one of kRules
		std::string text;  // one line; names the plugin, the quest / script / reference
	};

	// The one line about a NEW destination (not one of the twelve rules): an interior the entry leads into that has no door out.
	// a_cellLabel: its editor ID or token. Severity high, rule "no-way-out".
	inline constexpr std::string_view kNoWayOutRule = "no-way-out";
	Finding NoWayOut(std::string_view a_cellLabel);

	// The text a finding takes from the vanilla table (the cell it reads wasn't loaded).
	inline constexpr std::string_view kTableLabel = " (vanilla catalogue; the cell wasn't loaded)";

	// High first, then medium, then low; within a severity by rule rank, then in the order found.
	void Sort(std::vector<Finding>& a_findings);

	struct Counts
	{
		std::size_t high{ 0 }, medium{ 0 }, low{ 0 };
		std::size_t Total() const { return high + medium + low; }
		// What the warnings and `dr check` call a risk: high and medium. Low findings are only information.
		std::size_t Risky() const { return high + medium; }
	};
	Counts Count(std::span<const Finding> a_findings);

	// "DR: Warning: this door has 3 risk(s) (1 high). Run 'dr door-info' for details. They will be written into the patch as comments."
	// Empty when there is no risk (nothing high or medium).
	std::string WarningText(const Counts& a_counts);

	// ---- the comment lines of a patch file

	inline constexpr std::string_view kTag = "DR-RISK";

	// "; DR-RISK high alias-forced: <text>" (the text on one line).
	std::string CommentLine(const Finding& a_finding);
	std::vector<std::string> CommentLines(std::span<const Finding> a_findings);

	struct Comment
	{
		Severity    severity{ Severity::kLow };
		std::string rule;
		std::string text;
	};
	// Reads a comment line back ("; DR-RISK <severity> <rule>: <text>"; leading white space and a missing space after ';' are fine).
	// nullopt for any other line, including a ";OFF " line or a DR-RISK line that is badly formed.
	std::optional<Comment> ParseComment(std::string_view a_line);

	// Any line that starts a DR-RISK comment (also a badly formed one: such a line is ours and gets replaced by a refresh).
	bool IsRiskLine(std::string_view a_line);

	// Whether what a file says (its DR-RISK lines above an entry) differs from the findings now. Compared as sets of
	// (severity, rule, text); the destination-dependent rules and the lines from the vanilla table are left out on both sides.
	bool CommentsDiffer(std::span<const std::string> a_stored, std::span<const Finding> a_now);

	// ---- script names and events

	enum class ScriptClass
	{
		kNormal,
		kBenign,  // never reported
		kLock,    // only the lock state: "low" on a door
		kNoise    // house, bookshelf, music, light triggers: never reported
	};
	ScriptClass ClassifyScript(std::string_view a_name);

	// Case-insensitive; '*' matches any run of characters, nothing else is special.
	bool GlobMatch(std::string_view a_pattern, std::string_view a_text);

	enum class EventClass
	{
		kNone,        // not an event DoorRedirect lists
		kOther,
		kActivation
	};
	EventClass ClassifyEvent(std::string_view a_name);

	// The events of a script worth listing, in the order the table lists them, each once.
	// a_all: every function name of the script (with its parents); the result keeps the ones ClassifyEvent knows.
	std::vector<std::string> ListedEvents(std::span<const std::string> a_all);

	// A script on a load door (the reference or its DOOR base): how serious. nullopt = not reported (benign or noise).
	//   activation event: high; any other listed event, or the events aren't known: medium; lock-only script: low.
	std::optional<Severity> DoorScriptSeverity(std::string_view a_script, std::span<const std::string> a_events, bool a_eventsKnown);

	// A script on a trigger (or a linking reference): reported unless benign or noise.
	bool TriggerScriptReported(std::string_view a_script);

	// ---- wording

	// What names a form in a finding: plugin, local form ID, editor ID. An empty part is left out.
	struct FormText
	{
		std::string   plugin;
		std::uint32_t id{ 0 };  // plugin-relative (the load-order byte already removed)
		std::string   edid;
	};
	// "Skyrim.esm quest 0x0002610C MS02"
	std::string Describe(std::string_view a_kind, const FormText& a_form);
	// "MQ201EmbassyFrontDoorScript (OnActivate,OnLoad)"; without events just the name.
	std::string ScriptWithEvents(std::string_view a_script, std::string_view a_events);

	// ---- the vanilla fallback table (src/generated/VanillaDoorSignals.inc, made by tools/gen_vanilla_door_signals.py)

	enum class VanillaKind : std::uint8_t
	{
		kTrigger,     // a scripted trigger near the door
		kRefrScript,  // a script on the door reference
		kBaseScript,  // a script on the DOOR base object
		kLinkedRef    // a reference that links to the door has a script
	};

	struct VanillaItem
	{
		VanillaKind   kind;
		bool          arrival;   // on the other side (the cell the door leads to)
		const char*   plugin;    // owner of the object (triggers, linking references), "" = not known
		std::uint32_t id;        // its local form ID, 0 = not known
		const char*   edid;      // its editor ID, "" = none
		const char*   script;
		const char*   events;    // "OnActivate,OnLoad", "" = not known
		std::uint16_t distance;  // triggers: units from the door
	};

	struct VanillaDoor
	{
		const char*   token;  // "0x59803~Skyrim.esm"
		std::uint32_t first;
		std::uint16_t count;
	};

	// The items of a vanilla door by its token (empty when the catalogue has none).
	std::span<const VanillaItem> VanillaFor(std::string_view a_doorToken);
	std::size_t                  VanillaDoorCount();
	std::size_t                  VanillaItemCount();

	// A table item as a finding, a_arrival: which side the finding is about, a_subject: "the door" or "the arrival door 0x..~Plugin".
	// Triggers: medium (trigger-near). Scripts: the severity of DoorScriptSeverity (door-script). Linked refs: low (linking reference
	// with a script: medium) (linked-ref-user). nullopt = filtered out. The text ends with kTableLabel.
	std::optional<Finding> FromVanilla(const VanillaItem& a_item, std::string_view a_subject);

	// A script on a trigger found live: "Skyrim.esm trigger 0x00107056 StartSceneTrig (Script: OnTriggerEnter) 412 units from the door".
	std::string TriggerText(const FormText& a_trigger, std::string_view a_script, std::string_view a_events, int a_units, std::string_view a_subject);
}
