#include "PatchFile.h"

#include "Risks.h"

namespace PatchFile
{
	namespace
	{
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

		bool StartsWithNoCase(std::string_view a_text, std::string_view a_prefix)
		{
			return a_text.size() >= a_prefix.size() && EqualsNoCase(a_text.substr(0, a_prefix.size()), a_prefix);
		}

		std::string Lower(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		std::optional<std::uint32_t> ParseHex(std::string_view a_text)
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

		std::optional<float> ParseNumber(std::string_view a_text)
		{
			a_text = Trim(a_text);
			if (a_text.empty()) {
				return std::nullopt;
			}
			double     value = 0;
			const auto [end, ec] = std::from_chars(a_text.data(), a_text.data() + a_text.size(), value);
			if (ec != std::errc{} || end != a_text.data() + a_text.size() || !std::isfinite(value)) {
				return std::nullopt;
			}
			return static_cast<float>(value);
		}

		bool IsPluginName(std::string_view a_name)
		{
			if (a_name.empty() || a_name.find_first_of("\"|~<>:*?/\\") != std::string_view::npos) {
				return false;
			}
			const auto dot = a_name.rfind('.');
			if (dot == std::string_view::npos || dot == 0) {
				return false;
			}
			const auto ext = a_name.substr(dot);
			return EqualsNoCase(ext, ".esp") || EqualsNoCase(ext, ".esm") || EqualsNoCase(ext, ".esl");
		}

		// "0x1234~Skyrim.esm" or "edid:Name~Skyrim.esm".
		std::optional<Rules::FormRef> ParseRef(std::string_view a_text)
		{
			a_text = Trim(a_text);
			const auto tilde = a_text.find('~');
			if (tilde == std::string_view::npos) {
				return std::nullopt;
			}
			const auto id = Trim(a_text.substr(0, tilde));
			const auto plugin = Trim(a_text.substr(tilde + 1));
			if (!IsPluginName(plugin)) {
				return std::nullopt;
			}
			Rules::FormRef ref;
			ref.plugin = std::string(plugin);
			if (StartsWithNoCase(id, "edid:")) {
				const auto name = Trim(id.substr(5));
				const bool word = !name.empty() && std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
				if (!word) {
					return std::nullopt;
				}
				ref.editorId = std::string(name);
				return ref;
			}
			const auto value = ParseHex(id);
			if (!value) {
				return std::nullopt;
			}
			ref.localId = *value & 0x00FFFFFF;
			return ref;
		}

		std::vector<std::string_view> SplitLines(std::string_view a_text)
		{
			if (a_text.starts_with("\xEF\xBB\xBF")) {
				a_text.remove_prefix(3);
			}
			std::vector<std::string_view> lines;
			while (!a_text.empty()) {
				const auto end = a_text.find('\n');
				lines.push_back(a_text.substr(0, end));
				if (end == std::string_view::npos) {
					break;
				}
				a_text.remove_prefix(end + 1);
			}
			return lines;
		}

		struct ConditionKind
		{
			std::string_view prefix;
			bool             crc;
			bool             negate;
		};
		constexpr std::array kConditions{
			ConditionKind{ "NOT-CRC:"sv, true, true },
			ConditionKind{ "IS-CRC:"sv, true, false },
			ConditionKind{ "NOT:"sv, false, true },
			ConditionKind{ "IS:"sv, false, false },
		};

		const ConditionKind* ConditionOf(std::string_view a_field)
		{
			for (const auto& c : kConditions) {
				if (StartsWithNoCase(a_field, c.prefix)) {
					return &c;
				}
			}
			return nullptr;
		}

		// One NOT:/IS:/NOT-CRC:/IS-CRC: field -> a Condition expression, or an error text.
		std::variant<std::string, std::string> Translate(std::string_view a_field)  // index 0 = expression, 1 = error
		{
			const auto* c = ConditionOf(a_field);
			auto        arg = Trim(a_field.substr(c->prefix.size()));
			std::string crcText;
			if (c->crc) {
				const auto tilde = arg.find('~');
				if (tilde == std::string_view::npos) {
					return std::variant<std::string, std::string>(std::in_place_index<1>, std::format("'{}' must be {}<crc>~<plugin>", a_field, c->prefix));
				}
				const auto crc = ParseHex(arg.substr(0, tilde));
				if (!crc) {
					return std::variant<std::string, std::string>(std::in_place_index<1>, std::format("'{}': the CRC must be 1-8 hex digits", a_field));
				}
				crcText = std::format("0x{:X}", *crc);
				arg = Trim(arg.substr(tilde + 1));
			}
			if (!IsPluginName(arg)) {
				return std::variant<std::string, std::string>(std::in_place_index<1>, std::format("'{}': not a plugin file name (.esp/.esm/.esl)", a_field));
			}
			std::string expr;
			if (c->crc) {
				expr = std::format("(loaded(\"{0}\") && crc(\"{0}\") == {1})", arg, crcText);
				if (c->negate) {
					expr = "!" + expr;
				}
			} else {
				expr = std::format("{}loaded(\"{}\")", c->negate ? "!" : "", arg);
			}
			return std::variant<std::string, std::string>(std::in_place_index<0>, std::move(expr));
		}

		// "<key>:<value>" with a key of letters, digits, '_' or '-': a named field (0.7). Both parts trimmed.
		std::optional<std::pair<std::string_view, std::string_view>> SplitNamed(std::string_view a_field)
		{
			const auto colon = a_field.find(':');
			if (colon == std::string_view::npos) {
				return std::nullopt;
			}
			const auto key = Trim(a_field.substr(0, colon));
			if (key.empty() || !std::ranges::all_of(key, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; })) {
				return std::nullopt;
			}
			return std::pair{ key, Trim(a_field.substr(colon + 1)) };
		}

		std::vector<std::string> SplitFieldsOf(std::string_view a_content)
		{
			std::vector<std::string> fields;
			for (std::size_t start = 0;;) {
				const auto bar = a_content.find('|', start);
				fields.emplace_back(Trim(a_content.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start)));
				if (bar == std::string_view::npos) {
					break;
				}
				start = bar + 1;
			}
			return fields;
		}

		// The optional positional fields (angle, tilt, placement) at rest[first..positionalEnd) and the named fields from positionalEnd
		// on, shared by Door and Door-Navmesh. "" = ok, else why not.
		std::string ParseOptions(Rules::Rule& a_rule, std::span<const std::string> a_rest, std::size_t a_first, std::size_t a_positionalEnd)
		{
			const auto has = [&](std::size_t a_offset) { return a_positionalEnd > a_first + a_offset && !a_rest[a_first + a_offset].empty(); };
			if (has(0)) {
				const auto& text = a_rest[a_first];
				if (const auto doorFacing = ParseDoorFacing(text); doorFacing.isDoorFacing) {
					if (!doorFacing.value) {
						return doorFacing.error;
					}
					a_rule.doorFacing = *doorFacing.value;
				} else if (const auto compass = ParseCompass(text)) {
					a_rule.compassDegrees = *compass;
				} else if (const auto angle = ParseNumber(text)) {
					a_rule.angleDegrees = *angle;
				} else {
					return std::format("angle must be a number, N, NE, E, SE, S, SW, W, NW, door-facing or door-away (got '{}')", text);
				}
			}
			if (has(1)) {
				if (const auto tilt = ParseNumber(a_rest[a_first + 1])) {
					a_rule.tiltDegrees = *tilt;
				} else {
					return std::format("tilt must be a number (got '{}')", a_rest[a_first + 1]);
				}
			}
			if (has(2)) {
				const auto& p = a_rest[a_first + 2];
				if (EqualsNoCase(p, "navmesh")) {
					a_rule.placement = Rules::Placement::kNavmesh;
				} else if (EqualsNoCase(p, "exact")) {
					a_rule.placement = Rules::Placement::kExact;
				} else if (EqualsNoCase(p, "ground")) {
					a_rule.placement = Rules::Placement::kGround;
				} else if (EqualsNoCase(p, "safe")) {
					a_rule.placement = Rules::Placement::kSafe;
				} else {
					return std::format("placement must be navmesh, exact, ground or safe (got '{}')", p);
				}
			}
			bool seenWho = false, seenPrompt = false;
			for (std::size_t i = a_positionalEnd; i < a_rest.size(); ++i) {
				if (a_rest[i].empty()) {
					continue;  // a stray or trailing '|'
				}
				const auto named = SplitNamed(a_rest[i]);
				if (!named) {
					return std::format("'{}' comes after a named field: named fields (who:<value>, prompt:<text>) must be last", a_rest[i]);
				}
				const auto key = Lower(named->first);
				const auto value = named->second;
				if (key == "who") {
					if (std::exchange(seenWho, true)) {
						return "who is given twice";
					}
					if (EqualsNoCase(value, "all")) {
						a_rule.who = Rules::Who::kAll;
					} else if (EqualsNoCase(value, "player")) {
						a_rule.who = Rules::Who::kPlayer;
					} else if (EqualsNoCase(value, "npcs")) {
						a_rule.who = Rules::Who::kNpcs;
					} else {
						return std::format("who must be all, player or npcs (got '{}')", value);
					}
				} else if (key == "prompt") {
					if (std::exchange(seenPrompt, true)) {
						return "prompt is given twice";
					}
					if (!value.empty()) {
						a_rule.prompt = std::string(value);
					}
				} else {
					return std::format("unknown named field '{}:' (known: who, prompt{})", named->first, a_rule.navmesh ? "; winner: is the 4th field" : "");
				}
			}
			return {};
		}

		// "winner:<plugin>" (key case and spaces ignored, as for the other named fields): the value, else nullopt.
		std::optional<std::string_view> WinnerValue(std::string_view a_field)
		{
			const auto named = SplitNamed(a_field);
			if (named && EqualsNoCase(named->first, "winner")) {
				return named->second;
			}
			return std::nullopt;
		}

		struct Entry
		{
			std::optional<Rules::Rule> rule;
			std::string                error;
		};

		Entry ParseEntry(std::string_view a_content, std::string_view a_file, std::size_t a_line)
		{
			Entry entry;
			auto  fail = [&](std::string a_what) {
				entry.error = std::format("{} line {}: {}", a_file, a_line, a_what);
				return std::move(entry);
			};

			std::vector<std::string> fields;
			for (std::size_t start = 0;;) {
				const auto bar = a_content.find('|', start);
				fields.emplace_back(Trim(a_content.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start)));
				if (bar == std::string_view::npos) {
					break;
				}
				start = bar + 1;
			}

			std::size_t              pos = 0;
			std::vector<std::string> expressions;
			std::size_t              conditions = 0;
			while (pos < fields.size() && ConditionOf(fields[pos])) {
				++conditions;
				if (conditions <= kMaxConditions) {
					auto translated = Translate(fields[pos]);
					if (translated.index() == 1) {
						return fail(std::get<1>(translated));
					}
					expressions.push_back(std::move(std::get<0>(translated)));
				}
				++pos;
			}
			if (conditions > kMaxConditions) {
				return fail(std::format("too many conditions ({}, at most {})", conditions, kMaxConditions));
			}
			const std::span<const std::string> rest(fields.data() + pos, fields.size() - pos);
			// 0.7: named fields `<key>:<value>` follow the positional ones. The first field after the 5th that looks like one starts them.
			// (The angle, the first field after the 5th, may be door-facing:<door> / door-away:<door>, which looks like one but isn't.)
			std::size_t positional = rest.size();
			for (std::size_t i = 5; i < rest.size(); ++i) {
				if (SplitNamed(rest[i]) && !(i == 5 && ParseDoorFacing(rest[i]).isDoorFacing)) {
					positional = i;
					break;
				}
			}
			if (positional < 5 || positional > 8) {
				return fail(std::format("expected <door>|<x>|<y>|<z>|<destination cell>[|<angle>[|<tilt>[|<placement>]]][|who:<all|player|npcs>], got {} field(s)", positional));
			}

			Rules::Rule rule;
			rule.file = std::string(a_file);
			rule.index = a_line;
			rule.ini = true;
			rule.cellMayBeExterior = true;
			for (std::size_t i = 0; i < expressions.size(); ++i) {
				rule.whenText += (i ? " && " : "") + expressions[i];
			}
			rule.when = Condition::Expression::Parse(rule.whenText);
			if (!rule.when.ok()) {
				return fail(std::format("condition: {}", rule.when.error()));
			}

			if (const auto door = ParseRef(rest[0])) {
				rule.door = *door;
			} else {
				return fail(std::format("door must be 0x<hex>~<plugin> or edid:<editor id>~<plugin> (got '{}')", rest[0]));
			}
			std::array<float, 3> position{};
			for (std::size_t i = 0; i < 3; ++i) {
				const auto value = ParseNumber(rest[1 + i]);
				if (!value) {
					return fail(std::format("{} must be a number (got '{}')", "xyz"[i], rest[1 + i]));
				}
				position[i] = *value;
			}
			rule.position = position;
			if (const auto cell = ParseRef(rest[4])) {
				rule.cell = *cell;
			} else {
				return fail(std::format("destination (cell or worldspace) must be 0x<hex>~<plugin> or edid:<editor id>~<plugin> (got '{}')", rest[4]));
			}
			if (auto error = ParseOptions(rule, rest, 5, positional); !error.empty()) {
				return fail(std::move(error));
			}
			entry.rule = std::move(rule);
			return entry;
		}

		// 0.8: `Door-Navmesh = <door>|<navmesh>|<triangle>|winner:<plugin>[|<angle>[|<tilt>[|<placement>]]][|who:..][|prompt:..]`.
		Entry ParseNavmeshEntry(std::string_view a_content, std::string_view a_file, std::size_t a_line)
		{
			Entry entry;
			auto  fail = [&](std::string a_what) {
				entry.error = std::format("{} line {}: {}", a_file, a_line, a_what);
				return std::move(entry);
			};
			const auto fields = SplitFieldsOf(a_content);
			if (!fields.empty() && ConditionOf(fields[0])) {
				return fail("Door-Navmesh doesn't support conditions (IS:/NOT:) yet; use Door-Conditional with a position");
			}
			if (fields.size() < 4 || !WinnerValue(fields[3])) {
				return fail("expected <door>|<navmesh>|<triangle>|winner:<plugin>[|<angle>[|<tilt>[|<placement>]]][|who:<all|player|npcs>]; "
							"the winner:<plugin> field is required (the plugin whose version of the navmesh the triangle number is for)");
			}
			// Named fields start at the first field after the 4th that looks like one.
			std::size_t positional = fields.size();
			for (std::size_t i = 4; i < fields.size(); ++i) {
				if (SplitNamed(fields[i]) && !(i == 4 && ParseDoorFacing(fields[i]).isDoorFacing)) {
					positional = i;
					break;
				}
			}
			if (positional > 7) {
				return fail(std::format("too many fields before the named ones: after winner:<plugin> only <angle>|<tilt>|<placement> may follow (got {} field(s))", positional - 4));
			}

			Rules::Rule rule;
			rule.file = std::string(a_file);
			rule.index = a_line;
			rule.ini = true;
			if (const auto door = ParseRef(fields[0])) {
				rule.door = *door;
			} else {
				return fail(std::format("door must be 0x<hex>~<plugin> or edid:<editor id>~<plugin> (got '{}')", fields[0]));
			}
			Rules::NavmeshTarget target;
			if (const auto mesh = ParseRef(fields[1])) {
				target.mesh = *mesh;
			} else {
				return fail(std::format("navmesh must be 0x<hex>~<plugin> or edid:<editor id>~<plugin> (got '{}')", fields[1]));
			}
			{
				const auto& text = fields[2];
				std::uint32_t value = 0;
				const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
				if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || value > kMaxTriangle) {
					return fail(std::format("triangle must be a whole number from 0 to {} (got '{}')", kMaxTriangle, text));
				}
				target.triangle = value;
			}
			{
				const auto winner = *WinnerValue(fields[3]);
				if (!IsPluginName(winner)) {
					return fail(std::format("winner must be a plugin file name (.esp/.esm/.esl) (got '{}')", winner));
				}
				target.winner = std::string(winner);
			}
			rule.navmesh = std::move(target);
			if (auto error = ParseOptions(rule, fields, 4, positional); !error.empty()) {
				return fail(std::move(error));
			}
			entry.rule = std::move(rule);
			return entry;
		}
	}

	Rules::ParseResult Parse(std::string_view a_text, std::string_view a_fileName)
	{
		Rules::ParseResult result;
		const auto         lines = SplitLines(a_text);
		for (std::size_t i = 0; i < lines.size(); ++i) {
			const auto first = i + 1;
			const auto line = Trim(lines[i]);
			if (line.empty() || line[0] == ';') {
				continue;
			}
			const auto eq = line.find('=');
			if (eq == std::string_view::npos) {
				result.errors.push_back(std::format("{} line {}: expected 'Door = ...', 'Door-Conditional = ...' or 'Door-Navmesh = ...'", a_fileName, first));
				continue;
			}
			const auto key = Trim(line.substr(0, eq));
			std::string content(Trim(line.substr(eq + 1)));
			bool        broken = false;
			if (content.starts_with('{')) {
				content.erase(0, 1);
				auto close = content.find('}');
				while (close == std::string::npos && i + 1 < lines.size()) {
					const auto next = Trim(lines[++i]);
					if (next.empty() || next[0] == ';') {
						continue;
					}
					content += ' ';
					content += next;
					close = content.find('}');
				}
				if (close == std::string::npos) {
					result.errors.push_back(std::format("{} line {}: '{{' without a closing '}}'", a_fileName, first));
					continue;
				}
				const auto after = Trim(std::string_view(content).substr(close + 1));
				if (!after.empty() && after[0] != ';') {
					broken = true;
				}
				content.erase(close);
			}
			const bool navmesh = EqualsNoCase(key, "door-navmesh");
			if (!EqualsNoCase(key, "door") && !EqualsNoCase(key, "door-conditional") && !navmesh) {
				result.errors.push_back(std::format("{} line {}: unknown key '{}' (use Door, Door-Conditional or Door-Navmesh)", a_fileName, first, key));
				continue;
			}
			if (broken) {
				result.errors.push_back(std::format("{} line {}: unexpected text after '}}'", a_fileName, first));
				continue;
			}
			auto entry = navmesh ? ParseNavmeshEntry(content, a_fileName, first) : ParseEntry(content, a_fileName, first);
			if (entry.rule) {
				result.rules.push_back(std::move(*entry.rule));
			} else {
				result.errors.push_back(std::move(entry.error));
			}
		}
		return result;
	}

	std::optional<float> ParseCompass(std::string_view a_text)
	{
		static constexpr std::array<std::pair<std::string_view, float>, 8> kLetters{ {
			{ "N"sv, 0.0f }, { "NE"sv, 45.0f }, { "E"sv, 90.0f }, { "SE"sv, 135.0f },
			{ "S"sv, 180.0f }, { "SW"sv, 225.0f }, { "W"sv, 270.0f }, { "NW"sv, 315.0f } } };
		a_text = Trim(a_text);
		for (const auto& [name, degrees] : kLetters) {
			if (EqualsNoCase(a_text, name)) {
				return degrees;
			}
		}
		return std::nullopt;
	}

	DoorFacingParse ParseDoorFacing(std::string_view a_text)
	{
		DoorFacingParse out;
		a_text = Trim(a_text);
		bool away = false;
		std::string_view rest;
		if (StartsWithNoCase(a_text, "door-away"sv)) {
			away = true;
			rest = a_text.substr("door-away"sv.size());
		} else if (StartsWithNoCase(a_text, "door-facing"sv)) {
			rest = a_text.substr("door-facing"sv.size());
		} else {
			return out;
		}
		if (!rest.empty() && rest.front() != ':') {
			return out;  // door-awayX: not ours
		}
		out.isDoorFacing = true;
		Rules::DoorFacing facing;
		facing.away = away;
		if (!rest.empty()) {
			const auto token = Trim(rest.substr(1));
			const auto door = ParseRef(token);
			if (!door) {
				out.error = std::format("{} must be followed by nothing or by :<door>, a door reference as 0x<hex>~<plugin> or edid:<editor id>~<plugin> (got '{}')",
					away ? "door-away" : "door-facing", token);
				return out;
			}
			facing.door = *door;
		}
		out.value = std::move(facing);
		return out;
	}

	std::string FormatDoorFacing(const Rules::DoorFacing& a_facing)
	{
		auto text = std::string(a_facing.away ? "door-away" : "door-facing");
		if (a_facing.door) {
			text += ':';
			text += RefToken(*a_facing.door);
		}
		return text;
	}

	std::string RefToken(const Rules::FormRef& a_ref)
	{
		return a_ref.IsEditorId() ? std::format("edid:{}~{}", a_ref.editorId, a_ref.plugin) : std::format("0x{:X}~{}", a_ref.localId, a_ref.plugin);
	}

	std::string Hex(std::uint32_t a_value)
	{
		return std::format("0x{:X}", a_value);
	}

	std::string Fixed2(double a_value)
	{
		auto text = std::format("{:.2f}", a_value);
		if (text == "-0.00") {
			text = "0.00";
		}
		return text;
	}

	std::string FormatEntry(const EntryFields& a_entry)
	{
		auto text = std::format("Door = {}|{}|{}|{}|{}|{}|{}|{}", a_entry.door, Fixed2(a_entry.x), Fixed2(a_entry.y), Fixed2(a_entry.z), a_entry.cell,
			a_entry.angleText.empty() ? Fixed2(a_entry.angle) : a_entry.angleText, Fixed2(a_entry.tilt), a_entry.placement);
		if (!a_entry.who.empty() && !EqualsNoCase(a_entry.who, "all")) {
			text += "|who:" + Lower(a_entry.who);
		}
		if (!a_entry.prompt.empty()) {
			text += "|prompt:" + a_entry.prompt;
		}
		return text;
	}

	std::string NavmeshFragment(std::string_view a_meshToken, std::uint32_t a_triangle, std::string_view a_winner)
	{
		return std::format("navmesh {} triangle {} (winner: {})", a_meshToken, a_triangle, a_winner);
	}

	std::string NavmeshFields(std::string_view a_meshToken, std::uint32_t a_triangle, std::string_view a_winner)
	{
		return std::format("{}|{}|winner:{}", a_meshToken, a_triangle, a_winner);
	}

	std::string PromptError(std::string_view a_text)
	{
		if (a_text.find('|') != std::string_view::npos) {
			return "can't contain '|'";
		}
		if (std::ranges::any_of(a_text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; })) {
			return "can't contain control characters";
		}
		if (a_text.size() > kMaxPromptLength) {
			return std::format("is too long ({} characters, at most {})", a_text.size(), kMaxPromptLength);
		}
		return {};
	}

	Appended Append(std::string_view a_old, std::string_view a_note, std::string_view a_entryLine)
	{
		return Append(a_old, a_note, std::span<const std::string>{}, a_entryLine);
	}

	Appended Append(std::string_view a_old, std::string_view a_note, std::span<const std::string> a_riskLines, std::string_view a_entryLine)
	{
		Appended out;
		out.content = std::string(a_old);
		if (!out.content.empty() && out.content.back() != '\n') {
			out.content += '\n';
		}
		std::size_t lines = static_cast<std::size_t>(std::ranges::count(out.content, '\n'));
		std::string note(Trim(a_note));
		std::ranges::replace_if(note, [](char c) { return c == '\r' || c == '\n'; }, ' ');
		if (!note.empty()) {
			out.content += "; " + note + "\n";
			++lines;
		}
		for (const auto& risk : a_riskLines) {
			std::string text(Trim(risk));
			std::ranges::replace_if(text, [](char c) { return c == '\r' || c == '\n'; }, ' ');
			out.content += text + "\n";
			++lines;
		}
		out.entryLine = lines + 1;
		out.content += std::string(a_entryLine) + "\n";
		return out;
	}

	std::optional<std::string> NormalizeName(std::string_view a_argument)
	{
		auto name = std::string(Trim(a_argument));
		// A trailing "_DOOR.ini" or "_DOOR" (any case) is dropped, repeatedly, so the suffix can never double when the file name is built.
		for (bool again = true; again;) {
			again = false;
			for (const auto suffix : { kSuffix, std::string_view("_DOOR") }) {
				if (name.size() >= suffix.size() && EqualsNoCase(std::string_view(name).substr(name.size() - suffix.size()), suffix)) {
					name.erase(name.size() - suffix.size());
					name = std::string(Trim(name));
					again = true;
					break;
				}
			}
		}
		if (name.empty() || name.size() > 100 || name.back() == '.' || name.back() == ' ') {
			return std::nullopt;
		}
		for (const char c : name) {
			if (static_cast<unsigned char>(c) < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) {
				return std::nullopt;
			}
		}
		const auto stem = Lower(name.substr(0, name.find('.')));
		static constexpr std::array kReserved{ "con"sv, "prn"sv, "aux"sv, "nul"sv, "com1"sv, "com2"sv, "com3"sv, "com4"sv, "com5"sv, "com6"sv,
			"com7"sv, "com8"sv, "com9"sv, "lpt1"sv, "lpt2"sv, "lpt3"sv, "lpt4"sv, "lpt5"sv, "lpt6"sv, "lpt7"sv, "lpt8"sv, "lpt9"sv };
		if (std::ranges::find(kReserved, stem) != kReserved.end()) {
			return std::nullopt;
		}
		return name;
	}

	std::size_t CountEntries(std::string_view a_text)
	{
		std::size_t count = 0;
		const auto  lines = SplitLines(a_text);
		for (std::size_t i = 0; i < lines.size(); ++i) {
			const auto line = Trim(lines[i]);
			if (line.empty() || line[0] == ';') {
				continue;
			}
			const auto eq = line.find('=');
			if (eq == std::string_view::npos) {
				continue;
			}
			const auto key = Trim(line.substr(0, eq));
			if (EqualsNoCase(key, "door") || EqualsNoCase(key, "door-conditional") || EqualsNoCase(key, "door-navmesh")) {
				++count;
			}
			// A braced entry may continue on the following lines: skip to its closing brace.
			if (Trim(line.substr(eq + 1)).starts_with('{')) {
				std::string content(Trim(line.substr(eq + 1)));
				while (content.find('}') == std::string::npos && i + 1 < lines.size()) {
					content += ' ';
					content += std::string(Trim(lines[++i]));
				}
			}
		}
		return count;
	}

	std::string ListLine(int a_number, std::string_view a_name, std::size_t a_entries)
	{
		return std::format("{}. {}        ({})", a_number, a_name, a_entries == 1 ? std::string("1 entry") : std::format("{} entries", a_entries));
	}

	std::optional<int> ParseListNumber(std::string_view a_argument)
	{
		a_argument = Trim(a_argument);
		if (a_argument.size() < 5 || !a_argument.starts_with("--") || !a_argument.ends_with("--")) {
			return std::nullopt;
		}
		const auto digits = a_argument.substr(2, a_argument.size() - 4);
		if (digits.empty() || digits.size() > 6 || !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) {
			return std::nullopt;
		}
		int value = 0;
		std::from_chars(digits.data(), digits.data() + digits.size(), value);
		return value;
	}

	ListedPage MakePage(const std::vector<std::string>& a_all, int a_page, int a_perPage)
	{
		ListedPage out;
		const int  total = static_cast<int>(a_all.size());
		out.pages = std::max(1, (total + a_perPage - 1) / a_perPage);
		out.page = std::clamp(a_page, 1, out.pages);
		const int begin = (out.page - 1) * a_perPage;
		const int end = std::min(total, begin + a_perPage);
		out.firstNumber = begin + 1;
		for (int i = begin; i < end; ++i) {
			out.names.push_back(a_all[static_cast<std::size_t>(i)]);
		}
		return out;
	}

	std::optional<int> ResolvePage(std::string_view a_argument, int a_current, int a_pages)
	{
		a_argument = Trim(a_argument);
		int page = std::max(a_current, 1);
		if (a_argument.empty()) {
			// the current page
		} else if (EqualsNoCase(a_argument, "next")) {
			page = a_current + 1;
		} else if (EqualsNoCase(a_argument, "prev")) {
			page = a_current - 1;
		} else {
			if (a_argument.size() > 6 || !std::ranges::all_of(a_argument, [](char c) { return c >= '0' && c <= '9'; })) {
				return std::nullopt;
			}
			std::from_chars(a_argument.data(), a_argument.data() + a_argument.size(), page);
		}
		return std::clamp(page, 1, std::max(a_pages, 1));
	}

	void SortNames(std::vector<std::string>& a_names)
	{
		std::ranges::stable_sort(a_names, [](const std::string& a, const std::string& b) { return Less(a, b); });
	}
}

namespace PatchFile
{
	bool Less(std::string_view a_lhs, std::string_view a_rhs)
	{
		const auto key = [](char c) {
			const auto u = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c)));
			return u == '_' ? static_cast<unsigned char>(0x2F) : u;
		};
		return std::ranges::lexicographical_compare(a_lhs, a_rhs, [&](char a, char b) { return key(a) < key(b); });
	}

	std::optional<Rules::FormRef> ParseFormRef(std::string_view a_text)
	{
		return ParseRef(a_text);
	}

	std::size_t CountMatching(std::span<const Rules::Rule> a_rules, const std::function<bool(const Rules::Rule&)>& a_match)
	{
		return static_cast<std::size_t>(std::ranges::count_if(a_rules, [&](const Rules::Rule& r) { return a_match(r); }));
	}

	float Distance(const std::array<float, 3>& a_lhs, const std::array<float, 3>& a_rhs)
	{
		const float dx = a_lhs[0] - a_rhs[0], dy = a_lhs[1] - a_rhs[1], dz = a_lhs[2] - a_rhs[2];
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}

	std::vector<Hit> Nearby(std::string_view a_patch, std::span<const Rules::Rule> a_rules, const std::function<bool(const Rules::Rule&)>& a_match,
		const std::array<float, 3>& a_position)
	{
		std::vector<Hit> hits;
		for (const auto& rule : a_rules) {
			if (!rule.whenText.empty() || Distance(rule.position, a_position) > kNearUnits || !a_match(rule)) {
				continue;
			}
			if (const float d = Distance(rule.position, a_position); d <= kNearUnits) {
				hits.push_back({ std::string(a_patch), rule.index, d });
			}
		}
		return hits;
	}

	void SortNearest(std::vector<Hit>& a_hits)
	{
		std::ranges::stable_sort(a_hits, {}, &Hit::distance);
	}
}

// ---- 0.6: numbered entries, switching them off and on, selectors
namespace PatchFile
{
	namespace
	{
		// A line as the entry scanner sees it: its text, with a leading kOffPrefix taken off (off = true).
		struct Cooked
		{
			std::string_view text;
			bool             off{ false };
		};

		Cooked Cook(std::string_view a_raw)
		{
			const auto line = Trim(a_raw);
			if (line.starts_with(kOffPrefix)) {
				return { Trim(line.substr(kOffPrefix.size())), true };
			}
			if (line == kOffPrefix.substr(0, kOffPrefix.size() - 1)) {  // ";OFF" alone: a switched-off blank line
				return { {}, true };
			}
			return { line, false };
		}

		bool IsEntryKey(std::string_view a_key)
		{
			return EqualsNoCase(a_key, "door") || EqualsNoCase(a_key, "door-conditional") || EqualsNoCase(a_key, "door-navmesh");
		}

		std::vector<std::string> SplitFields(std::string_view a_content)
		{
			std::vector<std::string> fields;
			for (std::size_t start = 0;;) {
				const auto bar = a_content.find('|', start);
				fields.emplace_back(Trim(a_content.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start)));
				if (bar == std::string_view::npos) {
					break;
				}
				start = bar + 1;
			}
			return fields;
		}

		// The lines of a text, each with its terminator ("\n" or "\r\n"), so it can be written back unchanged.
		std::vector<std::string_view> SplitKeepingEnds(std::string_view a_text)
		{
			std::vector<std::string_view> lines;
			while (!a_text.empty()) {
				const auto end = a_text.find('\n');
				const auto length = end == std::string_view::npos ? a_text.size() : end + 1;
				lines.push_back(a_text.substr(0, length));
				a_text.remove_prefix(length);
			}
			return lines;
		}

		std::optional<int> ParsePositive(std::string_view a_digits)
		{
			if (a_digits.empty() || a_digits.size() > 6 || !std::ranges::all_of(a_digits, [](char c) { return c >= '0' && c <= '9'; })) {
				return std::nullopt;
			}
			int value = 0;
			std::from_chars(a_digits.data(), a_digits.data() + a_digits.size(), value);
			return value;
		}

		// "<rest> <last token>": the last whitespace-delimited token, and what is before it (trimmed).
		std::pair<std::string_view, std::string_view> SplitLastToken(std::string_view a_text)
		{
			a_text = Trim(a_text);
			const auto space = a_text.find_last_of(" \t");
			if (space == std::string_view::npos) {
				return { {}, a_text };
			}
			return { Trim(a_text.substr(0, space)), a_text.substr(space + 1) };
		}

		void SetFile(std::string_view a_file, bool& a_has, std::optional<int>& a_number, std::string& a_name)
		{
			a_file = Trim(a_file);
			a_has = !a_file.empty();
			if (!a_has) {
				return;
			}
			if (const auto number = ParseListNumber(a_file)) {
				a_number = *number;
			} else {
				a_name = std::string(a_file);
			}
		}
	}

	std::vector<EntryInfo> ListEntries(std::string_view a_text)
	{
		std::vector<EntryInfo> entries;
		const auto             lines = SplitLines(a_text);
		std::string            note;
		std::size_t            risks = 0;  // DR-RISK lines directly above (they don't replace the note)
		for (std::size_t i = 0; i < lines.size(); ++i) {
			const auto line = Cook(lines[i]);
			if (line.text.empty()) {
				note.clear();
				risks = 0;
				continue;
			}
			if (line.text[0] == ';') {
				if (!line.off) {
					if (Risks::IsRiskLine(line.text)) {
						++risks;
					} else {
						note = std::string(Trim(line.text.substr(1)));
						risks = 0;
					}
				} else {
					note.clear();
					risks = 0;
				}
				continue;
			}
			const auto eq = line.text.find('=');
			if (eq == std::string_view::npos || !IsEntryKey(Trim(line.text.substr(0, eq)))) {
				note.clear();
				risks = 0;
				continue;
			}
			EntryInfo entry;
			entry.number = entries.size() + 1;
			entry.firstLine = i + 1;
			entry.on = !line.off;
			entry.conditional = EqualsNoCase(Trim(line.text.substr(0, eq)), "door-conditional");
			entry.navmesh = EqualsNoCase(Trim(line.text.substr(0, eq)), "door-navmesh");
			entry.note = std::move(note);
			entry.riskComments = risks;
			note.clear();
			risks = 0;

			std::string content(Trim(line.text.substr(eq + 1)));
			bool        closed = true;
			if (content.starts_with('{')) {
				content.erase(0, 1);
				auto close = content.find('}');
				while (close == std::string::npos && i + 1 < lines.size()) {
					const auto next = Cook(lines[i + 1]);
					if (!entry.on && !next.off) {
						break;  // a switched-off entry only continues on switched-off lines
					}
					++i;
					if (next.off && entry.on) {
						continue;  // a switched-off line inside a live entry is a comment to the parser
					}
					if (next.text.empty() || next.text[0] == ';') {
						continue;
					}
					content += ' ';
					content += next.text;
					close = content.find('}');
				}
				closed = close != std::string::npos;
				if (closed) {
					content.erase(close);
				}
			}
			entry.lastLine = i + 1;

			const auto fields = SplitFields(content);
			std::size_t pos = 0;
			while (pos < fields.size() && ConditionOf(fields[pos])) {
				if (!entry.conditions.empty()) {
					entry.conditions += ", ";
				}
				entry.conditions += fields[pos];
				++pos;
			}
			if (entry.navmesh) {
				if (closed && pos == 0 && fields.size() >= 4 && WinnerValue(fields[3])) {
					entry.valid = true;
					entry.door = fields[0];
					// as written (the triangle may not be a number in a bad entry)
					entry.destination = std::format("navmesh {} triangle {} (winner: {})", fields[1], fields[2], *WinnerValue(fields[3]));
				}
			} else if (closed && fields.size() - pos >= 5) {
				entry.valid = true;
				entry.door = fields[pos];
				entry.x = fields[pos + 1];
				entry.y = fields[pos + 2];
				entry.z = fields[pos + 3];
				entry.destination = fields[pos + 4];
			}
			entries.push_back(std::move(entry));
		}
		return entries;
	}

	std::string EntryLine(const EntryInfo& a_entry)
	{
		const char* kind = a_entry.conditional ? "Door-Conditional" : (a_entry.navmesh ? "Door-Navmesh" : "Door");
		auto        text = std::format("{}. line {}  {}  {}  ", a_entry.number, a_entry.firstLine, a_entry.on ? "ON" : "OFF", kind);
		if (a_entry.valid && a_entry.navmesh) {
			text += std::format("{} -> {}", a_entry.door, a_entry.destination);
		} else if (a_entry.valid) {
			text += std::format("{} -> {} ({}, {}, {})", a_entry.door, a_entry.destination, a_entry.x, a_entry.y, a_entry.z);
		} else {
			text += "(cannot be read; see 'dr reload')";
		}
		if (!a_entry.conditions.empty()) {
			text += "  if " + a_entry.conditions;
		}
		if (a_entry.riskComments > 0) {
			text += std::format("  ({} risk comment{})", a_entry.riskComments, a_entry.riskComments == 1 ? "" : "s");
		}
		if (!a_entry.note.empty()) {
			text += "  ; " + a_entry.note;
		}
		return text;
	}

	RiskBlock RiskBlockAbove(std::string_view a_text, std::size_t a_entryLine)
	{
		RiskBlock block;
		const auto lines = SplitLines(a_text);
		if (a_entryLine < 2 || a_entryLine > lines.size() + 1) {
			return block;
		}
		std::size_t i = a_entryLine - 1;  // 1-based line a_entryLine - 1 is index a_entryLine - 2
		while (i >= 1 && Risks::IsRiskLine(lines[i - 1])) {
			block.lines.insert(block.lines.begin(), std::string(Trim(lines[i - 1])));
			--i;
		}
		block.count = block.lines.size();
		block.first = block.count ? i + 1 : 0;
		return block;
	}

	std::string SetRiskComments(std::string_view a_text, std::vector<RiskChange> a_changes)
	{
		std::string bom;
		if (a_text.starts_with("\xEF\xBB\xBF")) {
			bom = "\xEF\xBB\xBF";
			a_text.remove_prefix(3);
		}
		std::ranges::sort(a_changes, {}, &RiskChange::firstLine);
		const auto lines = SplitKeepingEnds(a_text);
		const bool fileIsCrlf = a_text.find("\r\n") != std::string_view::npos;
		std::string out = bom;
		std::size_t next = 0;  // the next change to apply
		// Which lines of the old blocks to drop: [first, first + count) of every change.
		std::vector<std::pair<std::size_t, std::size_t>> drops;
		for (const auto& change : a_changes) {
			const auto block = RiskBlockAbove(a_text, change.firstLine);
			if (block.count) {
				drops.emplace_back(block.first, block.first + block.count);
			}
		}
		for (std::size_t i = 0; i < lines.size(); ++i) {
			const std::size_t number = i + 1;
			if (std::ranges::any_of(drops, [&](const auto& d) { return number >= d.first && number < d.second; })) {
				continue;
			}
			while (next < a_changes.size() && a_changes[next].firstLine < number) {
				++next;  // a change for a line that doesn't exist (or was passed): ignored
			}
			if (next < a_changes.size() && a_changes[next].firstLine == number) {
				const auto& line = lines[i];
				const bool crlf = line.ends_with("\r\n") || (!line.ends_with('\n') && fileIsCrlf);
				for (const auto& risk : a_changes[next].lines) {
					out += risk;
					out += crlf ? "\r\n" : "\n";
				}
				++next;
			}
			out += lines[i];
		}
		return out;
	}

	Toggled SetEntry(std::string_view a_text, std::size_t a_number, std::optional<bool> a_on)
	{
		Toggled result;
		const auto entries = ListEntries(a_text);
		if (a_number < 1 || a_number > entries.size()) {
			return result;
		}
		const auto& entry = entries[a_number - 1];
		result.ok = true;
		result.nowOn = a_on.value_or(!entry.on);
		result.content = std::string(a_text);
		if (result.nowOn == entry.on) {
			return result;
		}
		result.changed = true;
		result.content.clear();
		const auto lines = SplitKeepingEnds(a_text);
		for (std::size_t i = 0; i < lines.size(); ++i) {
			auto line = std::string(lines[i]);
			if (i + 1 >= entry.firstLine && i + 1 <= entry.lastLine) {
				// After a BOM, and (when switching on) after the indentation.
				std::size_t at = line.starts_with("\xEF\xBB\xBF") ? 3 : 0;
				if (result.nowOn) {
					while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
						++at;
					}
					if (line.compare(at, kOffPrefix.size(), kOffPrefix) == 0) {
						line.erase(at, kOffPrefix.size());
					} else if (line.compare(at, kOffPrefix.size() - 1, kOffPrefix.substr(0, kOffPrefix.size() - 1)) == 0) {
						line.erase(at, kOffPrefix.size() - 1);  // ";OFF" alone on the line
					}
				} else {
					line.insert(at, kOffPrefix);
				}
			}
			result.content += line;
		}
		return result;
	}

	EntryArgs ParseEntryArgs(std::string_view a_tail)
	{
		EntryArgs args;
		const auto [before, last] = SplitLastToken(a_tail);
		std::string_view file = before;
		if (const auto number = ParseListNumber(last)) {
			args.entry = *number;
		} else {
			file = Trim(a_tail);  // no entry number: all of it is the file (the caller reports the missing number)
		}
		SetFile(file, args.hasFile, args.fileNumber, args.fileName);
		return args;
	}

	ListArgs ParseListArgs(std::string_view a_tail)
	{
		ListArgs args;
		const auto [before, last] = SplitLastToken(a_tail);
		std::string_view file = Trim(a_tail);
		if (EqualsNoCase(last, "next") || EqualsNoCase(last, "prev") || ParsePositive(last)) {
			args.page = std::string(last);
			file = before;
		}
		SetFile(file, args.hasFile, args.fileNumber, args.fileName);
		return args;
	}

	std::string FormatGameTime(float a_hour, float a_day, std::uint32_t a_month, std::uint32_t a_year)
	{
		static constexpr std::array kMonths{ "Morning Star"sv, "Sun's Dawn"sv, "First Seed"sv, "Rain's Hand"sv, "Second Seed"sv, "Midyear"sv,
			"Sun's Height"sv, "Last Seed"sv, "Hearthfire"sv, "Frostfall"sv, "Sun's Dusk"sv, "Evening Star"sv };
		// The game keeps the hour as a float (14.0833 for 14:05): a hair of slack so 844.998 minutes reads as 845.
		const auto total = std::clamp(static_cast<int>(std::floor(std::max(a_hour, 0.0f) * 60.0f + 0.01f)), 0, 24 * 60 - 1);
		return std::format("{:02}:{:02}, {} {}, 4E {}", total / 60, total % 60, static_cast<int>(std::floor(a_day)),
			kMonths[std::min<std::size_t>(a_month, kMonths.size() - 1)], a_year);
	}
}
