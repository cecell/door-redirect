#include "Risks.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>
#include <tuple>

namespace Risks
{
	namespace
	{
		char Lower(char a_c)
		{
			return static_cast<char>(std::tolower(static_cast<unsigned char>(a_c)));
		}

		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() && std::ranges::equal(a_lhs, a_rhs, [](char a, char b) { return Lower(a) == Lower(b); });
		}

		std::string_view Trim(std::string_view a_text)
		{
			const auto start = a_text.find_first_not_of(" \t\r\n");
			if (start == std::string_view::npos) {
				return {};
			}
			return a_text.substr(start, a_text.find_last_not_of(" \t\r\n") - start + 1);
		}

		std::string OneLine(std::string_view a_text)
		{
			std::string text(Trim(a_text));
			std::ranges::replace_if(text, [](char c) { return c == '\r' || c == '\n' || c == '\t'; }, ' ');
			return text;
		}

		// ---- RiskTables.inc: the one table of script names and events
		struct ScriptRule
		{
			ScriptClass      cls;
			std::string_view pattern;
		};
		constexpr ScriptRule kScriptRules[] = {
#define RISK_SCRIPT(cls, pattern) { ScriptClass::k##cls, pattern },
#define RISK_EVENT(cls, name)
#include "RiskTables.inc"
#undef RISK_SCRIPT
#undef RISK_EVENT
		};

		struct EventRule
		{
			EventClass       cls;
			std::string_view name;
		};
		constexpr EventRule kEventRules[] = {
#define RISK_SCRIPT(cls, pattern)
#define RISK_EVENT(cls, name) { EventClass::k##cls, name },
#include "RiskTables.inc"
#undef RISK_SCRIPT
#undef RISK_EVENT
		};

		// ---- the vanilla table
#include "generated/VanillaDoorSignals.inc"

		std::vector<std::string> SplitCommas(std::string_view a_text)
		{
			std::vector<std::string> out;
			while (!a_text.empty()) {
				const auto comma = a_text.find(',');
				const auto piece = Trim(a_text.substr(0, comma));
				if (!piece.empty()) {
					out.emplace_back(piece);
				}
				if (comma == std::string_view::npos) {
					break;
				}
				a_text.remove_prefix(comma + 1);
			}
			return out;
		}

		std::string Key(const Comment& a_comment)
		{
			return std::format("{}|{}|{}", Name(a_comment.severity), a_comment.rule, a_comment.text);
		}

		bool Compared(std::string_view a_rule, std::string_view a_text)
		{
			return !IsDestinationRule(a_rule) && a_text.find(kTableLabel) == std::string_view::npos;
		}
	}

	std::string_view Name(Severity a_severity)
	{
		switch (a_severity) {
		case Severity::kHigh:
			return "high";
		case Severity::kMedium:
			return "medium";
		default:
			return "low";
		}
	}

	std::optional<Severity> ParseSeverity(std::string_view a_text)
	{
		if (EqualsNoCase(a_text, "high")) {
			return Severity::kHigh;
		}
		if (EqualsNoCase(a_text, "medium")) {
			return Severity::kMedium;
		}
		if (EqualsNoCase(a_text, "low")) {
			return Severity::kLow;
		}
		return std::nullopt;
	}

	std::size_t RuleRank(std::string_view a_rule)
	{
		for (std::size_t i = 0; i < kRules.size(); ++i) {
			if (kRules[i] == a_rule) {
				return i;
			}
		}
		return kRules.size();
	}

	bool IsDestinationRule(std::string_view a_rule)
	{
		return a_rule == "arrival-side" || a_rule == "dest-watched-location" || a_rule == "location-property" || a_rule == kNoWayOutRule;
	}

	Finding NoWayOut(std::string_view a_cellLabel)
	{
		return { Severity::kHigh, std::string(kNoWayOutRule), std::format("the new destination {} has no door out: once inside, the player can't leave by a door", a_cellLabel) };
	}

	void Sort(std::vector<Finding>& a_findings)
	{
		std::ranges::stable_sort(a_findings, [](const Finding& a, const Finding& b) {
			if (a.severity != b.severity) {
				return a.severity > b.severity;
			}
			return RuleRank(a.rule) < RuleRank(b.rule);
		});
	}

	Counts Count(std::span<const Finding> a_findings)
	{
		Counts counts;
		for (const auto& finding : a_findings) {
			(finding.severity == Severity::kHigh ? counts.high : (finding.severity == Severity::kMedium ? counts.medium : counts.low))++;
		}
		return counts;
	}

	std::string WarningText(const Counts& a_counts)
	{
		if (a_counts.Risky() == 0) {
			return {};
		}
		return std::format("DR: Warning: this door has {} risk(s) ({} high). Run 'dr door-info' for details. They will be written into the patch as comments.", a_counts.Risky(), a_counts.high);
	}

	std::string CommentLine(const Finding& a_finding)
	{
		return std::format("; {} {} {}: {}", kTag, Name(a_finding.severity), a_finding.rule, OneLine(a_finding.text));
	}

	std::vector<std::string> CommentLines(std::span<const Finding> a_findings)
	{
		std::vector<std::string> lines;
		lines.reserve(a_findings.size());
		for (const auto& finding : a_findings) {
			lines.push_back(CommentLine(finding));
		}
		return lines;
	}

	bool IsRiskLine(std::string_view a_line)
	{
		auto line = Trim(a_line);
		if (line.empty() || line.front() != ';') {
			return false;
		}
		line = Trim(line.substr(1));
		if (line.size() < kTag.size() || !EqualsNoCase(line.substr(0, kTag.size()), kTag)) {
			return false;
		}
		return line.size() == kTag.size() || line[kTag.size()] == ' ' || line[kTag.size()] == '\t';
	}

	std::optional<Comment> ParseComment(std::string_view a_line)
	{
		if (!IsRiskLine(a_line)) {
			return std::nullopt;
		}
		auto line = Trim(Trim(a_line).substr(1));
		line = Trim(line.substr(kTag.size()));
		const auto space = line.find_first_of(" \t");
		if (space == std::string_view::npos) {
			return std::nullopt;
		}
		const auto severity = ParseSeverity(line.substr(0, space));
		line = Trim(line.substr(space));
		const auto colon = line.find(':');
		if (!severity || colon == std::string_view::npos || colon == 0) {
			return std::nullopt;
		}
		Comment comment;
		comment.severity = *severity;
		comment.rule = std::string(Trim(line.substr(0, colon)));
		comment.text = std::string(Trim(line.substr(colon + 1)));
		if (comment.rule.empty() || comment.rule.find_first_of(" \t") != std::string::npos) {
			return std::nullopt;
		}
		return comment;
	}

	bool CommentsDiffer(std::span<const std::string> a_stored, std::span<const Finding> a_now)
	{
		std::set<std::string> stored;
		std::set<std::string> now;
		for (const auto& line : a_stored) {
			if (const auto comment = ParseComment(line); comment && Compared(comment->rule, comment->text)) {
				stored.insert(Key(*comment));
			}
		}
		for (const auto& finding : a_now) {
			if (Compared(finding.rule, finding.text)) {
				now.insert(Key({ finding.severity, finding.rule, OneLine(finding.text) }));
			}
		}
		return stored != now;
	}

	bool GlobMatch(std::string_view a_pattern, std::string_view a_text)
	{
		std::size_t p = 0, t = 0;
		std::size_t star = std::string_view::npos, mark = 0;
		while (t < a_text.size()) {
			if (p < a_pattern.size() && a_pattern[p] == '*') {
				star = p++;
				mark = t;
			} else if (p < a_pattern.size() && Lower(a_pattern[p]) == Lower(a_text[t])) {
				++p;
				++t;
			} else if (star != std::string_view::npos) {
				p = star + 1;
				t = ++mark;
			} else {
				return false;
			}
		}
		while (p < a_pattern.size() && a_pattern[p] == '*') {
			++p;
		}
		return p == a_pattern.size();
	}

	ScriptClass ClassifyScript(std::string_view a_name)
	{
		for (const auto& rule : kScriptRules) {
			if (GlobMatch(rule.pattern, a_name)) {
				return rule.cls;
			}
		}
		return ScriptClass::kNormal;
	}

	EventClass ClassifyEvent(std::string_view a_name)
	{
		for (const auto& rule : kEventRules) {
			if (EqualsNoCase(rule.name, a_name)) {
				return rule.cls;
			}
		}
		return EventClass::kNone;
	}

	std::vector<std::string> ListedEvents(std::span<const std::string> a_all)
	{
		std::vector<std::string> events;
		for (const auto& rule : kEventRules) {
			if (std::ranges::any_of(a_all, [&](const std::string& name) { return EqualsNoCase(name, rule.name); })) {
				events.emplace_back(rule.name);
			}
		}
		return events;
	}

	std::optional<Severity> DoorScriptSeverity(std::string_view a_script, std::span<const std::string> a_events, bool a_eventsKnown)
	{
		switch (ClassifyScript(a_script)) {
		case ScriptClass::kBenign:
		case ScriptClass::kNoise:
			return std::nullopt;
		case ScriptClass::kLock:
			return Severity::kLow;
		default:
			break;
		}
		if (!a_eventsKnown) {
			return Severity::kMedium;
		}
		for (const auto& event : a_events) {
			if (ClassifyEvent(event) == EventClass::kActivation) {
				return Severity::kHigh;
			}
		}
		return Severity::kMedium;
	}

	bool TriggerScriptReported(std::string_view a_script)
	{
		const auto cls = ClassifyScript(a_script);
		return cls != ScriptClass::kBenign && cls != ScriptClass::kNoise;
	}

	std::string Describe(std::string_view a_kind, const FormText& a_form)
	{
		std::string text;
		if (!a_form.plugin.empty()) {
			text += a_form.plugin + " ";
		}
		text += a_kind;
		if (a_form.id != 0) {
			text += std::format(" 0x{:08X}", a_form.id);
		}
		if (!a_form.edid.empty()) {
			text += " " + a_form.edid;
		}
		return text;
	}

	std::string ScriptWithEvents(std::string_view a_script, std::string_view a_events)
	{
		return a_events.empty() ? std::string(a_script) : std::format("{} ({})", a_script, a_events);
	}

	std::string TriggerText(const FormText& a_trigger, std::string_view a_script, std::string_view a_events, int a_units, std::string_view a_subject)
	{
		return std::format("{} ({}{}{}) {} units from {}", Describe("trigger", a_trigger), a_script, a_events.empty() ? "" : ": ", a_events, a_units, a_subject);
	}

	std::span<const VanillaItem> VanillaFor(std::string_view a_doorToken)
	{
		const auto* begin = std::begin(kVanillaDoors);
		const auto* end = std::end(kVanillaDoors);
		const auto* it = std::lower_bound(begin, end, a_doorToken, [](const VanillaDoor& a_door, std::string_view a_token) { return std::string_view(a_door.token) < a_token; });
		if (it == end || std::string_view(it->token) != a_doorToken) {
			return {};
		}
		return { kVanillaItems + it->first, it->count };
	}

	std::size_t VanillaDoorCount()
	{
		return std::size(kVanillaDoors);
	}

	std::size_t VanillaItemCount()
	{
		return std::size(kVanillaItems);
	}

	std::optional<Finding> FromVanilla(const VanillaItem& a_item, std::string_view a_subject)
	{
		const FormText who{ a_item.plugin, a_item.id, a_item.edid };
		const std::string_view events = a_item.events;
		const std::string_view script = a_item.script;
		const auto list = SplitCommas(events);
		Finding finding;
		switch (a_item.kind) {
		case VanillaKind::kTrigger:
			if (!TriggerScriptReported(script)) {
				return std::nullopt;
			}
			finding.severity = Severity::kMedium;
			finding.rule = "trigger-near";
			finding.text = TriggerText(who, script, events, a_item.distance, a_subject);
			break;
		case VanillaKind::kRefrScript:
		case VanillaKind::kBaseScript: {
			const auto severity = DoorScriptSeverity(script, list, !list.empty());
			if (!severity) {
				return std::nullopt;
			}
			finding.severity = *severity;
			finding.rule = "door-script";
			finding.text = a_item.kind == VanillaKind::kRefrScript
				? std::format("{} has script {}", a_subject, ScriptWithEvents(script, events))
				: std::format("{} (base door {}) has script {}", a_subject, *a_item.edid ? a_item.edid : "(no editor ID known)", ScriptWithEvents(script, events));
			break;
		}
		case VanillaKind::kLinkedRef:
			if (!TriggerScriptReported(script)) {
				return std::nullopt;
			}
			finding.severity = Severity::kMedium;
			finding.rule = "linked-ref-user";
			finding.text = std::format("{} links to {} and has script {}", Describe("reference", who), a_subject, ScriptWithEvents(script, events));
			break;
		}
		if (a_item.arrival) {
			finding.severity = std::min(finding.severity, Severity::kMedium);
			finding.text = std::format("{}: {}", finding.rule, finding.text);
			finding.rule = "arrival-side";
		}
		finding.text += kTableLabel;
		return finding;
	}
}
