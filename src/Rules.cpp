#include "Rules.h"

#include <nlohmann/json.hpp>

namespace Rules
{
	namespace
	{
		using json = nlohmann::json;

		std::string_view Trim(std::string_view a_text)
		{
			const auto start = a_text.find_first_not_of(" \t\r\n");
			if (start == std::string_view::npos) {
				return {};
			}
			const auto end = a_text.find_last_not_of(" \t\r\n");
			return a_text.substr(start, end - start + 1);
		}

		bool EqualsNoCase(std::string_view a_lhs, std::string_view a_rhs)
		{
			return a_lhs.size() == a_rhs.size() &&
			       std::ranges::equal(a_lhs, a_rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		std::optional<std::uint32_t> Hex(std::string_view a_text)
		{
			a_text = Trim(a_text);
			if (a_text.starts_with("0x") || a_text.starts_with("0X")) {
				a_text.remove_prefix(2);
			}
			if (a_text.empty() || a_text.size() > 8) {
				return std::nullopt;
			}
			std::uint32_t value = 0;
			const auto [end, ec] = std::from_chars(a_text.data(), a_text.data() + a_text.size(), value, 16);
			if (ec != std::errc{} || end != a_text.data() + a_text.size()) {
				return std::nullopt;
			}
			return value;
		}

		bool IsPluginName(std::string_view a_name)
		{
			const auto dot = a_name.rfind('.');
			if (dot == std::string_view::npos) {
				return false;
			}
			const auto ext = a_name.substr(dot);
			return EqualsNoCase(ext, ".esp") || EqualsNoCase(ext, ".esm") || EqualsNoCase(ext, ".esl");
		}

		// Collects problems with one rule; the rule is kept only if there are none.
		struct Problems
		{
			std::vector<std::string> list;
			void Add(std::string a_what) { list.push_back(std::move(a_what)); }
		};

		std::optional<std::array<float, 3>> Point(const json& a_value)
		{
			if (!a_value.is_array() || a_value.size() != 3) {
				return std::nullopt;
			}
			std::array<float, 3> out{};
			for (std::size_t i = 0; i < 3; ++i) {
				if (!a_value[i].is_number()) {
					return std::nullopt;
				}
				out[i] = a_value[i].get<float>();
				if (!std::isfinite(out[i])) {
					return std::nullopt;
				}
			}
			return out;
		}

		std::optional<float> Number(const json& a_object, const char* a_key, Problems& a_problems)
		{
			if (!a_object.contains(a_key)) {
				return std::nullopt;
			}
			const auto& value = a_object[a_key];
			if (!value.is_number() || !std::isfinite(value.get<double>())) {
				a_problems.Add(std::format("\"{}\" must be a number", a_key));
				return std::nullopt;
			}
			return value.get<float>();
		}

		std::optional<std::string> Text(const json& a_object, const char* a_key, Problems& a_problems)
		{
			if (!a_object.contains(a_key)) {
				return std::nullopt;
			}
			const auto& value = a_object[a_key];
			if (!value.is_string()) {
				a_problems.Add(std::format("\"{}\" must be a string", a_key));
				return std::nullopt;
			}
			return value.get<std::string>();
		}

		const std::array kKnownRuleKeys{ "name"sv, "door"sv, "when"sv, "doorPosition"sv, "tolerance"sv, "minZ"sv, "to"sv, "who"sv };
		const std::array kKnownToKeys{ "cell"sv, "world"sv, "position"sv, "angle"sv, "placement"sv };

		void UnknownKeys(const json& a_object, std::span<const std::string_view> a_known, std::string_view a_where, Problems& a_problems)
		{
			for (const auto& [key, value] : a_object.items()) {
				if (std::ranges::find(a_known, key) == a_known.end()) {
					a_problems.Add(std::format("unknown key \"{}\"{}", key, a_where));
				}
			}
		}

		std::optional<Rule> ParseRule(const json& a_value, Rule a_rule, Problems& a_problems)
		{
			if (!a_value.is_object()) {
				a_problems.Add("must be an object { ... }");
				return std::nullopt;
			}
			UnknownKeys(a_value, kKnownRuleKeys, "", a_problems);
			if (auto name = Text(a_value, "name", a_problems)) {
				a_rule.name = *name;
			}

			if (auto door = Text(a_value, "door", a_problems)) {
				if (auto ref = ParseFormRef(*door, false)) {
					a_rule.door = *ref;
				} else {
					a_problems.Add(std::format("\"door\" must be \"<form ID>|<plugin>\", e.g. \"0x0001A2B3|Skyrim.esm\" (got \"{}\")", *door));
				}
			} else if (!a_value.contains("door")) {
				a_problems.Add("missing \"door\"");
			}

			if (auto when = Text(a_value, "when", a_problems)) {
				a_rule.whenText = *when;
			}
			a_rule.when = Condition::Expression::Parse(a_rule.whenText);
			if (!a_rule.when.ok()) {
				a_problems.Add(std::format("\"when\": {}", a_rule.when.error()));
			}

			if (a_value.contains("doorPosition")) {
				if (auto point = Point(a_value["doorPosition"])) {
					a_rule.doorPosition = point;
				} else {
					a_problems.Add("\"doorPosition\" must be [x, y, z]");
				}
			}
			if (auto tolerance = Number(a_value, "tolerance", a_problems)) {
				if (*tolerance < 0.0f) {
					a_problems.Add("\"tolerance\" can't be negative");
				}
				a_rule.tolerance = *tolerance;
			}
			if (auto minZ = Number(a_value, "minZ", a_problems)) {
				a_rule.minZ = *minZ;
			}

			if (auto who = Text(a_value, "who", a_problems)) {
				if (EqualsNoCase(*who, "all")) {
					a_rule.who = Who::kAll;
				} else if (EqualsNoCase(*who, "player")) {
					a_rule.who = Who::kPlayer;
				} else if (EqualsNoCase(*who, "npcs")) {
					a_rule.who = Who::kNpcs;
				} else {
					a_problems.Add(std::format("\"who\" must be \"all\", \"player\" or \"npcs\" (got \"{}\")", *who));
				}
			}

			if (!a_value.contains("to")) {
				a_problems.Add("missing \"to\" (the destination)");
				return std::nullopt;
			}
			const auto& to = a_value["to"];
			if (!to.is_object()) {
				a_problems.Add("\"to\" must be an object { ... }");
				return std::nullopt;
			}
			UnknownKeys(to, kKnownToKeys, " in \"to\"", a_problems);
			const auto cell = Text(to, "cell", a_problems);
			const auto world = Text(to, "world", a_problems);
			if (cell && world) {
				a_problems.Add("\"to\" takes \"cell\" (an interior) or \"world\" (an exterior), not both");
			} else if (cell) {
				if (auto ref = ParseFormRef(*cell, true)) {
					a_rule.cell = *ref;
				} else {
					a_problems.Add(std::format("\"to.cell\" must be \"<form ID>|<plugin>\" or an editor ID (got \"{}\")", *cell));
				}
			} else if (world) {
				if (auto ref = ParseFormRef(*world, true)) {
					a_rule.world = *ref;
				} else {
					a_problems.Add(std::format("\"to.world\" must be \"<form ID>|<plugin>\" or an editor ID (got \"{}\")", *world));
				}
			} else if (!to.contains("cell") && !to.contains("world")) {
				a_problems.Add("\"to\" needs \"cell\" (an interior) or \"world\" (an exterior)");
			}
			if (!to.contains("position")) {
				a_problems.Add("missing \"to.position\" [x, y, z]");
			} else if (auto point = Point(to["position"])) {
				a_rule.position = *point;
			} else {
				a_problems.Add("\"to.position\" must be [x, y, z]");
			}
			if (auto angle = Number(to, "angle", a_problems)) {
				a_rule.angleDegrees = *angle;
			}
			if (auto placement = Text(to, "placement", a_problems)) {
				if (EqualsNoCase(*placement, "navmesh")) {
					a_rule.placement = Placement::kNavmesh;
				} else if (EqualsNoCase(*placement, "exact")) {
					a_rule.placement = Placement::kExact;
				} else if (EqualsNoCase(*placement, "ground")) {
					a_rule.placement = Placement::kGround;
				} else if (EqualsNoCase(*placement, "safe")) {
					a_rule.placement = Placement::kSafe;
				} else {
					a_problems.Add(std::format("\"to.placement\" must be \"navmesh\", \"exact\", \"ground\" or \"safe\" (got \"{}\")", *placement));
				}
			}
			if (!a_problems.list.empty()) {
				return std::nullopt;
			}
			return a_rule;
		}
	}

	std::string FormRef::Describe() const
	{
		if (IsEditorId()) {
			return plugin.empty() ? editorId : std::format("edid:{}~{}", editorId, plugin);
		}
		return std::format("{:06X}|{}", localId, plugin);
	}

	std::string Rule::Label() const
	{
		if (ini) {
			return std::format("{} line {}", file, index);
		}
		return name.empty() ? std::format("{} rule {}", file, index) : std::format("{} rule {} ({})", file, index, name);
	}

	std::string_view Name(Placement a_placement)
	{
		switch (a_placement) {
		case Placement::kNavmesh:
			return "navmesh";
		case Placement::kExact:
			return "exact";
		case Placement::kGround:
			return "ground";
		case Placement::kSafe:
			return "safe";
		}
		return "?";
	}

	std::string_view Name(Who a_who)
	{
		switch (a_who) {
		case Who::kAll:
			return "all";
		case Who::kPlayer:
			return "player";
		case Who::kNpcs:
			return "npcs";
		}
		return "?";
	}

	std::optional<FormRef> ParseFormRef(std::string_view a_text, bool a_allowEditorId)
	{
		a_text = Trim(a_text);
		if (a_text.empty()) {
			return std::nullopt;
		}
		if (const auto bar = a_text.find('|'); bar != std::string_view::npos) {
			const auto id = Hex(a_text.substr(0, bar));
			const auto plugin = Trim(a_text.substr(bar + 1));
			if (!id || !IsPluginName(plugin)) {
				return std::nullopt;
			}
			FormRef ref;
			ref.localId = *id & 0x00FFFFFF;  // the load-order byte, if given, means nothing here
			ref.plugin = std::string(plugin);
			return ref;
		}
		if (!a_allowEditorId) {
			return std::nullopt;
		}
		const bool word = std::ranges::all_of(a_text, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
		if (!word) {
			return std::nullopt;
		}
		FormRef ref;
		ref.editorId = std::string(a_text);
		return ref;
	}

	ParseResult ParseFile(std::string_view a_json, std::string_view a_fileName)
	{
		ParseResult result;
		json root;
		try {
			root = json::parse(a_json, nullptr, true, true);  // allow comments
		} catch (const json::parse_error& e) {
			result.errors.push_back(std::format("{}: not valid JSON: {}", a_fileName, e.what()));
			return result;
		}
		if (!root.is_object() || !root.contains("rules") || !root["rules"].is_array()) {
			result.errors.push_back(std::format("{}: expected {{ \"rules\": [ ... ] }}", a_fileName));
			return result;
		}
		std::size_t index = 0;
		for (const auto& value : root["rules"]) {
			Rule rule;
			rule.file = std::string(a_fileName);
			rule.index = ++index;
			if (value.is_object() && value.contains("name") && value["name"].is_string()) {
				rule.name = value["name"].get<std::string>();
			}
			const auto label = rule.Label();
			Problems problems;
			auto parsed = ParseRule(value, std::move(rule), problems);
			for (const auto& problem : problems.list) {
				result.errors.push_back(std::format("{}: {}", label, problem));
			}
			if (parsed) {
				result.rules.push_back(std::move(*parsed));
			}
		}
		return result;
	}
}
