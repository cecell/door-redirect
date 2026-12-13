// Unit tests for DoorRedirect's rule files, conditions and CRC (no game needed). Run by ctest, or: build\...\door_tests.exe

#include "Checks.h"
#include "Condition.h"
#include "Crc32.h"
#include "ExteriorGrid.h"
#include "Facing.h"
#include "GameSupport.h"
#include "NavmeshFile.h"
#include "PatchFile.h"
#include "PluginScan.h"
#include "PlannerGuard.h"
#include "Risks.h"
#include "Rules.h"

#include <iostream>
#include <limits>

namespace
{
	int g_failures = 0;
	int g_checks = 0;

	void Check(bool a_ok, std::string_view a_what)
	{
		++g_checks;
		if (!a_ok) {
			++g_failures;
			std::cerr << "FAIL: " << a_what << '\n';
		}
	}

	bool EqualsNoCase(std::string_view a, std::string_view b)
	{
		return a.size() == b.size() && std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
	}

	// A pretend load order: A.esp and B.esm loaded; C.esp on disk but not loaded; D.esp absent.
	Condition::Environment Env()
	{
		Condition::Environment env;
		env.loaded = [](std::string_view a_name) { return EqualsNoCase(a_name, "A.esp") || EqualsNoCase(a_name, "B.esm"); };
		env.crc = [](std::string_view a_name) -> std::optional<std::uint32_t> {
			if (EqualsNoCase(a_name, "A.esp")) {
				return 0x1A2B3C4Du;
			}
			if (EqualsNoCase(a_name, "C.esp")) {
				return 0x0000BEEFu;
			}
			return std::nullopt;
		};
		return env;
	}

	bool Eval(std::string_view a_text)
	{
		const auto e = Condition::Expression::Parse(a_text);
		return e.ok() && e.Evaluate(Env());
	}

	bool ParseFails(std::string_view a_text)
	{
		return !Condition::Expression::Parse(a_text).ok();
	}
}

int main()
{
	// --- Exterior destination cells: grid index and worldspace bounds.
	{
		Check(ExteriorGrid::Index(0.0f) == 0 && ExteriorGrid::Index(4095.9f) == 0 && ExteriorGrid::Index(4096.0f) == 1, "grid: 0..4095 is cell 0, 4096 is cell 1");
		Check(ExteriorGrid::Index(-0.5f) == -1 && ExteriorGrid::Index(-4096.0f) == -1 && ExteriorGrid::Index(-4096.5f) == -2, "grid: negative positions round down");
		Check(ExteriorGrid::Index(22000.0f) == 5 && ExteriorGrid::Index(-49000.0f) == -12, "grid: Riverwood 04 is (5, -12) from its position");
		Check(!ExteriorGrid::Index(std::numeric_limits<float>::quiet_NaN()) && !ExteriorGrid::Index(std::numeric_limits<float>::infinity()), "grid: NaN and infinity have no cell");
		Check(!ExteriorGrid::Index(4096.0f * 40000.0f) && !ExteriorGrid::Index(-4096.0f * 40000.0f), "grid: beyond the signed 16-bit index has no cell");
		Check(ExteriorGrid::Index(4096.0f * 32767.0f) == 32767 && ExteriorGrid::Index(-4096.0f * 32768.0f) == -32768, "grid: the ends of the 16-bit range are fine");
		// Tamriel in cell indices (-57,-43)..(62,51), as in the plugin.
		Check(ExteriorGrid::BoundsContain(-57.0f, -43.0f, 62.0f, 51.0f, 5, -12), "bounds: (5,-12) is inside Tamriel (cell indices)");
		Check(!ExteriorGrid::BoundsContain(-57.0f, -43.0f, 62.0f, 51.0f, 100, 0) && !ExteriorGrid::BoundsContain(-57.0f, -43.0f, 62.0f, 51.0f, 0, -60),
			"bounds: far outside is out");
		Check(ExteriorGrid::BoundsContain(-57.0f, -43.0f, 62.0f, 51.0f, 63, 51) && !ExteriorGrid::BoundsContain(-57.0f, -43.0f, 62.0f, 51.0f, 64, 51),
			"bounds: one cell of slack, no more");
		// The same box in world units.
		Check(ExteriorGrid::BoundsContain(-57.0f * 4096.0f, -43.0f * 4096.0f, 62.0f * 4096.0f, 51.0f * 4096.0f, 5, -12), "bounds: (5,-12) is inside Tamriel (world units)");
		Check(!ExteriorGrid::BoundsContain(-57.0f * 4096.0f, -43.0f * 4096.0f, 62.0f * 4096.0f, 51.0f * 4096.0f, 100, 0), "bounds: far outside is out (world units)");
		Check(ExteriorGrid::BoundsContain(0.0f, 0.0f, 0.0f, 0.0f, 500, -500), "bounds: an all-zero box means no bounds, so everything");
		Check(ExteriorGrid::BoundsContain(-3.0f, -3.0f, 3.0f, 3.0f, 0, 0) && !ExteriorGrid::BoundsContain(-3.0f, -3.0f, 3.0f, 3.0f, 5, 0), "bounds: a small interior-style world");
		Check(ExteriorGrid::BoundsContain(std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f, 1.0f, 9, 9), "bounds: a NaN box is treated as no bounds");
	}

	// --- CRC-32: the standard check value, and the same answer in pieces.
	Check(Crc32::Update(0, "123456789", 9) == 0xCBF43926u, "CRC-32 of 123456789 is CBF43926");
	Check(Crc32::Update(0, "", 0) == 0u, "CRC-32 of nothing is 0");
	{
		std::string text(1000, 'x');
		for (std::size_t i = 0; i < text.size(); ++i) {
			text[i] = static_cast<char>(i * 7 + 3);
		}
		const auto whole = Crc32::Update(0, text.data(), text.size());
		const auto parts = Crc32::Update(Crc32::Update(0, text.data(), 333), text.data() + 333, text.size() - 333);
		Check(whole == parts, "CRC-32 in two pieces equals the whole");
		const auto path = std::filesystem::temp_directory_path() / "door_tests_crc.bin";
		{
			std::ofstream out(path, std::ios::binary);
			out.write(text.data(), static_cast<std::streamsize>(text.size()));
		}
		Check(Crc32::OfFile(path) == whole, "CRC-32 of a file equals the CRC of its bytes");
		std::filesystem::remove(path);
		Check(!Crc32::OfFile(path), "CRC-32 of a missing file is nothing");
	}

	// --- Conditions.
	Check(Eval(""), "empty condition is true");
	Check(Eval("   "), "blank condition is true");
	Check(Eval("true"), "true");
	Check(!Eval("false"), "false");
	Check(Eval("loaded(\"A.esp\")"), "loaded A");
	Check(Eval("loaded(\"a.ESP\")"), "plugin names ignore case");
	Check(!Eval("loaded(\"C.esp\")"), "C is not loaded");
	Check(Eval("!loaded(\"C.esp\")"), "!loaded C");
	Check(Eval("loaded(\"A.esp\") && !loaded(\"C.esp\")"), "A loaded and C not");
	Check(!Eval("loaded(\"A.esp\") && loaded(\"C.esp\")"), "A and C");
	Check(Eval("loaded(\"C.esp\") || loaded(\"B.esm\")"), "C or B");
	Check(!Eval("loaded(\"C.esp\") || loaded(\"D.esp\")"), "C or D");
	Check(Eval("loaded(\"C.esp\") && loaded(\"D.esp\") || loaded(\"A.esp\")"), "&& binds tighter than || (true case)");
	Check(!Eval("loaded(\"C.esp\") && (loaded(\"D.esp\") || loaded(\"A.esp\"))"), "parentheses change the grouping");
	Check(Eval("!(loaded(\"C.esp\") || loaded(\"D.esp\"))"), "! over a group");
	Check(Eval("!!loaded(\"A.esp\")"), "double !");
	Check(Eval("crc(\"A.esp\") == 0x1A2B3C4D"), "crc ==, 0x and upper case");
	Check(Eval("crc(\"A.esp\") == 1a2b3c4d"), "crc ==, no 0x, lower case");
	Check(!Eval("crc(\"A.esp\") == 0x1A2B3C4E"), "crc == wrong value");
	Check(Eval("crc(\"A.esp\") != 0x1A2B3C4E"), "crc != other value");
	Check(Eval("crc(\"C.esp\") == BEEF"), "crc with fewer than 8 digits");
	Check(!Eval("crc(\"D.esp\") == 0"), "crc of a missing file is never equal");
	Check(Eval("crc(\"D.esp\") != 0"), "crc of a missing file is always unequal");
	Check(Eval("  loaded( \"A.esp\" )&&crc(\"A.esp\")==0x1A2B3C4D  "), "spacing is free");
	Check(Eval("loaded(\"Open Cities Skyrim.esp\") || true"), "plugin names may contain spaces");
	{
		const auto e = Condition::Expression::Parse("crc(\"A.esp\") == 1 && (crc(\"C.esp\") != 2 || loaded(\"X.esp\"))");
		const auto names = e.CrcPlugins();
		Check(names.size() == 2 && names[0] == "A.esp" && names[1] == "C.esp", "CrcPlugins lists the crc() plugins");
	}
	for (const auto text : { "loaded"sv, "loaded(A.esp)"sv, "loaded(\"A.esp\""sv, "loaded(\"\")"sv, "loaded(\"A.esp\") &&"sv,
			 "&& loaded(\"A.esp\")"sv, "loaded(\"A.esp\") & loaded(\"B.esm\")"sv, "loaded(\"A.esp\") | loaded(\"B.esm\")"sv,
			 "(loaded(\"A.esp\")"sv, "loaded(\"A.esp\"))"sv, "crc(\"A.esp\")"sv, "crc(\"A.esp\") == "sv, "crc(\"A.esp\") == 123456789"sv,
			 "crc(\"A.esp\") == 0xZZ"sv, "crc(\"A.esp\") = 1"sv, "trueish"sv, "loadedx(\"A.esp\")"sv, "exists(\"A.esp\")"sv, "!"sv }) {
		Check(ParseFails(text), std::format("'{}' is a syntax error", text));
	}
	Check(!Condition::Expression::Parse("loaded(\"A.esp\") &&").Evaluate(Env()), "a broken expression evaluates false");
	Check(Condition::Expression::Parse("loaded(\"A.esp\") && ").error().find("character") != std::string::npos, "errors say where");

	// --- Form references.
	{
		const auto r = Rules::ParseFormRef("0x0001A2B3|Skyrim.esm", false);
		Check(r && r->localId == 0x01A2B3 && r->plugin == "Skyrim.esm", "formid|plugin");
		const auto full = Rules::ParseFormRef("0x0501A2B3|Some Mod.esp", false);
		Check(full && full->localId == 0x01A2B3, "load-order byte dropped");
		Check(Rules::ParseFormRef(" 3C | Skyrim.esm ", false).has_value(), "spaces and short IDs");
		Check(!Rules::ParseFormRef("0x1A2B3|Skyrim", false), "plugin needs an extension");
		Check(!Rules::ParseFormRef("XYZ|Skyrim.esm", false), "bad hex");
		Check(!Rules::ParseFormRef("WhiterunBanneredMare", false), "editor ID refused for doors");
		const auto edid = Rules::ParseFormRef("WhiterunBanneredMare", true);
		Check(edid && edid->editorId == "WhiterunBanneredMare", "editor ID allowed for cells");
		Check(!Rules::ParseFormRef("Whiterun Bannered Mare", true), "editor IDs have no spaces");
	}

	// --- Rule files.
	{
		const auto result = Rules::ParseFile(R"json({
			// a comment
			"rules": [
				{
					"name": "inn back door",
					"door": "0x0001A2B3|Skyrim.esm",
					"when": "loaded(\"A.esp\") && !loaded(\"C.esp\")",
					"doorPosition": [100, -200.5, 64],
					"tolerance": 3,
					"minZ": -10000,
					"who": "player",
					"to": { "cell": "WhiterunBanneredMare", "position": [1, 2, 3], "angle": 90, "placement": "safe" }
				},
				{
					"door": "1A2B4|Skyrim.esm",
					"to": { "world": "0x3C|Skyrim.esm", "position": [10, 20, 30] }
				}
			]
		})json",
			"test.json");
		Check(result.errors.empty(), "valid file has no errors");
		Check(result.rules.size() == 2, "two rules");
		if (result.rules.size() == 2) {
			const auto& a = result.rules[0];
			Check(a.name == "inn back door" && a.index == 1 && a.file == "test.json", "rule label parts");
			Check(a.when.ok() && a.when.Evaluate(Env()), "rule condition parsed");
			Check(a.doorPosition && (*a.doorPosition)[1] == -200.5f && a.tolerance == 3.0f && a.minZ == -10000.0f, "door checks");
			Check(a.who == Rules::Who::kPlayer && a.placement == Rules::Placement::kSafe, "who and placement");
			Check(a.cell && a.cell->editorId == "WhiterunBanneredMare" && !a.world, "interior destination");
			Check(a.angleDegrees == 90.0f && a.position[2] == 3.0f, "angle and position");
			const auto& b = result.rules[1];
			Check(b.world && b.world->localId == 0x3C && !b.cell, "exterior destination");
			Check(b.tolerance == 2.0f && b.minZ == -30000.0f && !b.doorPosition, "defaults: tolerance 2, minZ -30000, no door position");
			Check(b.placement == Rules::Placement::kNavmesh && b.who == Rules::Who::kAll && !b.angleDegrees, "defaults: navmesh, all, no angle");
			Check(b.Label() == "test.json rule 2" && a.Label() == "test.json rule 1 (inn back door)", "labels");
		}
	}
	{
		const auto result = Rules::ParseFile(R"json({ "rules": [
			{ "door": "0x1|Skyrim.esm", "to": { "cell": "X", "world": "Y", "position": [0,0,0] } },
			{ "door": "Foo", "to": { "cell": "X", "position": [0,0,0] } },
			{ "door": "0x1|Skyrim.esm", "when": "loaded(", "to": { "cell": "X", "position": [0,0,0] } },
			{ "door": "0x1|Skyrim.esm", "to": { "cell": "X", "position": [0,0] } },
			{ "door": "0x1|Skyrim.esm", "to": { "cell": "X", "position": [0,0,0], "placement": "teleport" } },
			{ "door": "0x1|Skyrim.esm", "doorPos": [0,0,0], "to": { "cell": "X", "position": [0,0,0] } },
			{ "door": "0x1|Skyrim.esm" },
			{ "door": "0x1|Skyrim.esm", "tolerance": -1, "to": { "cell": "X", "position": [0,0,0] } },
			{ "door": "0x1|Skyrim.esm", "to": { "cell": "X", "position": [0,0,0] }, "who": "everyone" },
			{ "door": "0x1|Skyrim.esm", "to": { "cell": "X", "position": [0,0,0] } }
		] })json",
			"bad.json");
		Check(result.rules.size() == 1 && result.rules[0].index == 10, "only the last rule is valid");
		Check(result.errors.size() >= 9, std::format("each bad rule reports ({} errors)", result.errors.size()));
		const auto mentions = [&](std::string_view a_text) {
			return std::ranges::any_of(result.errors, [&](const std::string& e) { return e.find(a_text) != std::string::npos; });
		};
		Check(mentions("not both"), "cell and world together refused");
		Check(mentions("\"door\" must be"), "bad door refused");
		Check(mentions("\"when\""), "bad condition refused");
		Check(mentions("unknown key \"doorPos\""), "misspelled key reported");
		Check(mentions("missing \"to\""), "missing destination reported");
		Check(mentions("bad.json rule 3"), "errors name the file and rule");
	}
	Check(!Rules::ParseFile("{ nope", "x.json").errors.empty(), "invalid JSON reported");
	Check(!Rules::ParseFile("[]", "x.json").errors.empty(), "wrong top level reported");

	// --- The rule files shipped in config\DoorRedirect must parse cleanly.
	{
		std::size_t files = 0;
		for (const auto& entry : std::filesystem::directory_iterator(DOOR_CONFIG_DIR)) {
			if (entry.path().extension() != ".json") {
				continue;
			}
			++files;
			std::ifstream     in(entry.path(), std::ios::binary);
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			const auto        result = Rules::ParseFile(text, entry.path().filename().string());
			for (const auto& error : result.errors) {
				std::cerr << error << '\n';
			}
			Check(result.errors.empty() && !result.rules.empty(), std::format("{} parses without errors", entry.path().filename().string()));
		}
		Check(files > 0, "config\\DoorRedirect has rule files");
	}

	// --- Patch files (_DOOR.ini)
	{
		const auto parse = [](std::string_view a_text) { return PatchFile::Parse(a_text, "t_DOOR.ini"); };
		const auto whenOk = [](const Rules::Rule& a_rule) { return a_rule.when.ok() && a_rule.when.Evaluate(Env()); };

		// A full entry, as the game writes it.
		auto r = parse("Door = 0x16072~Skyrim.esm|23545.00|-44728.00|-74.30|0x9712~Skyrim.esm|90.00|-5.00|navmesh\n");
		Check(r.errors.empty() && r.rules.size() == 1, "full INI entry parses");
		if (r.rules.size() == 1) {
			const auto& e = r.rules[0];
			Check(e.ini && e.index == 1 && e.file == "t_DOOR.ini", "INI entry knows its file and line");
			Check(e.door.localId == 0x16072 && e.door.plugin == "Skyrim.esm" && !e.door.IsEditorId(), "door form and plugin");
			Check(e.position[0] == 23545.0f && e.position[1] == -44728.0f && std::abs(e.position[2] + 74.3f) < 1e-3f, "position");
			Check(e.cell && e.cell->localId == 0x9712 && e.cell->plugin == "Skyrim.esm" && e.cellMayBeExterior, "destination cell");
			Check(e.angleDegrees && *e.angleDegrees == 90.0f && !e.compassDegrees, "numeric angle");
			Check(e.tiltDegrees == -5.0f, "tilt");
			Check(e.placement == Rules::Placement::kNavmesh && e.who == Rules::Who::kAll, "placement navmesh, who all");
			Check(e.whenText.empty() && whenOk(e), "no condition = always");
			Check(e.Label() == "t_DOOR.ini line 1", "INI label names the line");
		}

		// A destination naming a worldspace parses like a cell (the parser can't tell the form types apart; Game resolves cell first, then worldspace).
		r = parse("Door = 0x13419~Skyrim.esm|21933.84|-45633.19|-118.67|0x3C~Skyrim.esm|326.14|1.46|navmesh\n"
		          "Door = 0x13419~Skyrim.esm|1|2|3|edid:Tamriel~Skyrim.esm\n"
		          "Door = 0x133E9~Skyrim.esm|23259.79|-44484.37|-8.19|0x9712~Skyrim.esm|312.41|4.14|navmesh\n");
		Check(r.errors.empty() && r.rules.size() == 3, "worldspace and exterior-cell destinations parse");
		if (r.rules.size() == 3) {
			Check(r.rules[0].cell && !r.rules[0].cell->IsEditorId() && r.rules[0].cell->localId == 0x3C && r.rules[0].cell->plugin == "Skyrim.esm" &&
				r.rules[0].cellMayBeExterior && !r.rules[0].world, "worldspace token 0x3C~Skyrim.esm");
			Check(r.rules[1].cell && r.rules[1].cell->IsEditorId() && r.rules[1].cell->editorId == "Tamriel" && r.rules[1].cell->plugin == "Skyrim.esm" &&
				r.rules[1].cellMayBeExterior, "worldspace token edid:Tamriel~Skyrim.esm");
			Check(r.rules[2].cell && r.rules[2].cell->localId == 0x9712, "an exterior cell token still parses");
		}
		r = parse("Door = 0x1~A.esp|1|2|3|Tamriel\n");
		Check(r.errors.size() == 1 && r.errors[0].find("worldspace") != std::string::npos, "a destination without ~plugin is refused");

		// The formatted entry round-trips with a worldspace token.
		r = parse(PatchFile::FormatEntry({ "0x13419~Skyrim.esm", "0x3C~Skyrim.esm", 1.0, 2.0, 3.0, 4.0, 5.0, "navmesh" }) + "\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].cell && r.rules[0].cell->localId == 0x3C, "FormatEntry with a worldspace token parses back");

		// Defaults and empty optional fields.
		r = parse("Door = 0x1~A.esp|1|2|3|0x2~A.esp\nDoor = 0x1~A.esp|1|2|3|0x2~A.esp|||exact\nDoor = 0x1~A.esp|1|2|3|0x2~A.esp|45|\n");
		Check(r.errors.empty() && r.rules.size() == 3, "optional fields may be left out or empty");
		if (r.rules.size() == 3) {
			Check(!r.rules[0].angleDegrees && !r.rules[0].compassDegrees && r.rules[0].tiltDegrees == 0.0f && r.rules[0].placement == Rules::Placement::kNavmesh,
				"defaults: angle 0, tilt 0, navmesh");
			Check(!r.rules[1].angleDegrees && r.rules[1].placement == Rules::Placement::kExact && r.rules[1].index == 2, "empty angle and tilt, placement exact");
			Check(r.rules[2].angleDegrees && *r.rules[2].angleDegrees == 45.0f && r.rules[2].tiltDegrees == 0.0f, "trailing empty tilt");
		}

		// Comments, blank lines, case, whitespace, CRLF, BOM.
		r = parse("\xEF\xBB\xBF; a comment\r\n\r\n   ; indented comment\r\n  dOOr  =  0x1 ~ A.esp | 1 | 2 | 3 | 0x2 ~ A.esp | SW | -10 | SAFE \r\n");
		Check(r.errors.empty() && r.rules.size() == 1, "comments, blanks, case and spaces are tolerated");
		if (r.rules.size() == 1) {
			Check(r.rules[0].index == 4 && r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 225.0f && r.rules[0].placement == Rules::Placement::kSafe,
				"line number counts comments; compass SW = 225; placement case-insensitive");
		}

		// Compass letters.
		Check(PatchFile::ParseCompass("N") == 0.0f && PatchFile::ParseCompass("e") == 90.0f && PatchFile::ParseCompass("Se") == 135.0f &&
				  PatchFile::ParseCompass("S") == 180.0f && PatchFile::ParseCompass("w") == 270.0f && PatchFile::ParseCompass("nw") == 315.0f &&
				  PatchFile::ParseCompass("NE") == 45.0f,
			"compass letters");
		Check(!PatchFile::ParseCompass("X") && !PatchFile::ParseCompass("NNE") && !PatchFile::ParseCompass("90"), "not a compass letter");

		// Editor ID forms.
		r = parse("Door = edid:MyDoorRef_01~A.esp|1|2|3|edid:WhiterunBanneredMare~Skyrim.esm\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].door.IsEditorId() && r.rules[0].door.editorId == "MyDoorRef_01" &&
				  r.rules[0].door.plugin == "A.esp" && r.rules[0].cell && r.rules[0].cell->editorId == "WhiterunBanneredMare" && r.rules[0].cell->plugin == "Skyrim.esm",
			"edid: forms carry their plugin");
		Check(r.rules.size() == 1 && r.rules[0].door.Describe() == "edid:MyDoorRef_01~A.esp", "edid form describes itself");

		// Ready-made ESL ids are plugin-relative; a load-order byte is dropped.
		r = parse("Door = 0xFE000ABC~A.esl|1|2|3|0x0A000002~A.esp\n");
		Check(r.rules.size() == 1 && r.rules[0].door.localId == 0x000ABC && r.rules[0].cell->localId == 2, "load-order byte ignored");

		// Door-Conditional with braces, several lines, conditions.
		r = parse("Door-Conditional = {\n"
				  "    NOT:C.esp|\n"
				  "    IS:A.esp|\n"
				  "    ; a comment inside\n"
				  "    NOT-CRC:0000BEEF~A.esp|\n"
				  "    IS-CRC:0x1a2b3c4d~A.esp|\n"
				  "    0x5~B.esm|10|20|30|0x6~B.esm|N|0|ground\n"
				  "}\n"
				  "Door = 0x7~B.esm|1|2|3|0x8~B.esm\n");
		Check(r.errors.empty() && r.rules.size() == 2, "braced multi-line entry, then a plain one");
		if (r.rules.size() == 2) {
			const auto& e = r.rules[0];
			Check(e.index == 1 && e.door.localId == 5 && e.position[2] == 30.0f && e.placement == Rules::Placement::kGround && e.compassDegrees && *e.compassDegrees == 0.0f,
				"entry inside braces");
			Check(whenOk(e), "NOT:C IS:A NOT-CRC:BEEF~A IS-CRC:1A2B3C4D~A hold in the test load order");
			Check(r.rules[1].index == 9, "the next entry's line number counts the brace lines");
		}
		const auto cond = [&](std::string_view a_conditions) {
			const auto parsed = parse(std::format("Door-Conditional = {{ {}|0x5~B.esm|1|2|3|0x6~B.esm }}", a_conditions));
			return parsed.rules.size() == 1 && whenOk(parsed.rules[0]);
		};
		Check(cond("IS:A.esp") && cond("is:a.ESP") && !cond("IS:C.esp") && !cond("IS:D.esp"), "IS: is true only when loaded");
		Check(cond("NOT:C.esp") && cond("NOT:D.esp") && !cond("NOT:A.esp"), "NOT: is true only when not loaded");
		Check(cond("IS-CRC:1A2B3C4D~A.esp") && !cond("IS-CRC:00000001~A.esp") && !cond("IS-CRC:0000BEEF~C.esp") && !cond("IS-CRC:1~D.esp"),
			"IS-CRC: loaded and the CRC matches (a file that is not loaded fails)");
		Check(!cond("NOT-CRC:1A2B3C4D~A.esp") && cond("NOT-CRC:00000001~A.esp") && cond("NOT-CRC:0000BEEF~C.esp") && cond("NOT-CRC:1~D.esp"),
			"NOT-CRC: the opposite, also true for a plugin that is not loaded");
		Check(!cond("IS:A.esp|NOT:B.esm") && cond("IS:A.esp|IS:B.esm") && !cond("IS:A.esp|IS:C.esp"), "conditions are ANDed");
		Check(cond("IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp"), "exactly 10 conditions are fine");
		r = parse("Door-Conditional = IS:A.esp|0x5~B.esm|1|2|3|0x6~B.esm\nDoor = { 0x5~B.esm|1|2|3|0x6~B.esm }\nDoor-Conditional = 0x5~B.esm|1|2|3|0x6~B.esm\n");
		Check(r.errors.empty() && r.rules.size() == 3 && r.rules[0].whenText == "loaded(\"A.esp\")" && r.rules[1].whenText.empty(),
			"braces are optional on one line, and plain Door = { } works; conditions translate to a Condition expression");
		r = parse("Door-Conditional = { IS:A.esp|NOT-CRC:ab~B.esm|0x5~B.esm|1|2|3|0x6~B.esm }");
		Check(r.rules.size() == 1 && r.rules[0].whenText == "loaded(\"A.esp\") && !(loaded(\"B.esm\") && crc(\"B.esm\") == 0xAB)", "translated condition text");
		r = parse("Door-Conditional = { IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|IS:A.esp|0x5~B.esm|1|2|3|0x6~B.esm }");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("too many conditions (11, at most 10)") != std::string::npos, "11 conditions is an error");

		// Errors: each names the file and line; the good entries around them survive.
		r = parse("Door = 0x1~A.esp|x|2|3|0x2~A.esp\n"            // 1 bad number
				  "Door = 0x1~A.esp|1|2|3|0x2~A.esp|Q\n"           // 2 bad angle
				  "Door = 0x1~A.esp|1|2|3|0x2~A.esp|0|up\n"        // 3 bad tilt
				  "Door = 0x1~A.esp|1|2|3|0x2~A.esp|0|0|fly\n"     // 4 bad placement
				  "Door = 0x1~A.esp|1|2|3\n"                       // 5 too few fields
				  "Door = 0x1~A.esp|1|2|3|0x2~A.esp|0|0|exact|x\n"  // 6 too many
				  "Door = 0x1|1|2|3|0x2~A.esp\n"                   // 7 no plugin
				  "Door = 0x1~A.txt|1|2|3|0x2~A.esp\n"             // 8 not a plugin
				  "Door = zz~A.esp|1|2|3|0x2~A.esp\n"              // 9 bad hex
				  "Door = 0x1~A.esp|1|2|3|edid:bad name~A.esp\n"   // 10 bad edid
				  "Doorway = 0x1~A.esp|1|2|3|0x2~A.esp\n"          // 11 unknown key
				  "just some text\n"                               // 12 no '='
				  "Door-Conditional = { 0x1~A.esp|1|2|3|0x2~A.esp\n"  // 13 never closed ...
				  "Door = 0x1~A.esp|1|2|3|0x2~A.esp\n");
		Check(r.rules.empty() && r.errors.size() == 13, std::format("bad entries are all reported ({} of 13)", r.errors.size()));
		const auto errorMentions = [&](std::string_view a_text) {
			return std::ranges::any_of(r.errors, [&](const std::string& e) { return e.find(a_text) != std::string::npos; });
		};
		Check(errorMentions("t_DOOR.ini line 1: x must be a number") && errorMentions("line 2: angle must be") && errorMentions("line 3: tilt must be") &&
				  errorMentions("line 4: placement must be") && errorMentions("line 5: expected") && errorMentions("line 7: door must be") && errorMentions("line 11: unknown key 'Doorway'") &&
				  errorMentions("line 12: expected 'Door = ") && errorMentions("line 13: '{' without a closing '}'"),
			"errors name file, line and reason");
		r = parse("Door = 0x1~A.esp|1|2|3|0x2~A.esp\nDoor = bad\nDoor = 0x3~A.esp|1|2|3|0x4~A.esp\n");
		Check(r.rules.size() == 2 && r.errors.size() == 1 && r.rules[1].index == 3, "a bad entry doesn't stop the next ones");
		r = parse("Door-Conditional = { IS:A.txt|0x5~B.esm|1|2|3|0x6~B.esm }\nDoor-Conditional = { NOT-CRC:xyz~A.esp|0x5~B.esm|1|2|3|0x6~B.esm }\n"
				  "Door-Conditional = { IS-CRC:12|0x5~B.esm|1|2|3|0x6~B.esm }\nDoor = { 0x5~B.esm|1|2|3|0x6~B.esm } junk\n");
		Check(r.rules.empty() && r.errors.size() == 4, "bad conditions and text after '}' are errors");
		Check(parse("").rules.empty() && parse("; only comments\n\n").errors.empty(), "empty file");

		// What the game writes parses back to the same thing.
		const PatchFile::EntryFields fields{ "0x16072~Skyrim.esm", "0x9712~Skyrim.esm", 23545.0, -44728.0, -74.3, 90.0, -5.0, "navmesh" };
		const auto line = PatchFile::FormatEntry(fields);
		Check(line == "Door = 0x16072~Skyrim.esm|23545.00|-44728.00|-74.30|0x9712~Skyrim.esm|90.00|-5.00|navmesh", "FormatEntry matches the spec's example");
		r = parse(line);
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].door.localId == 0x16072 && r.rules[0].tiltDegrees == -5.0f && r.rules[0].cell->localId == 0x9712,
			"a written entry parses back");
		Check(PatchFile::Fixed2(-0.001) == "0.00" && PatchFile::Fixed2(1.005) != "" && PatchFile::Fixed2(12.3456) == "12.35" && PatchFile::Hex(0xAB12) == "0xAB12" &&
				  PatchFile::Hex(0) == "0x0",
			"number and hex formatting");

		// Appending to a file.
		auto appended = PatchFile::Append("", "", line);
		Check(appended.content == line + "\n" && appended.entryLine == 1, "append to an empty file");
		appended = PatchFile::Append("; header\nDoor = x", "my note", line);
		Check(appended.content == "; header\nDoor = x\n; my note\n" + line + "\n" && appended.entryLine == 4, "a missing final newline is added; the note line counts");
		appended = PatchFile::Append("a\nb\n", "  ", line);
		Check(appended.content == "a\nb\n" + line + "\n" && appended.entryLine == 3, "no note, no note line");
		appended = PatchFile::Append("a\n", "two\nlines", line);
		Check(appended.content == "a\n; two lines\n" + line + "\n" && appended.entryLine == 3, "a note stays on one line");

		// Patch names.
		Check(PatchFile::NormalizeName("MyPatch") == "MyPatch" && PatchFile::NormalizeName("MyPatch_DOOR.ini") == "MyPatch" &&
				  PatchFile::NormalizeName("  My Patch_door.INI ") == "My Patch" && PatchFile::NormalizeName("a.b") == "a.b",
			"patch names: suffix stripped, spaces kept");
		Check(!PatchFile::NormalizeName("") && !PatchFile::NormalizeName("_DOOR.ini") && !PatchFile::NormalizeName("a/b") && !PatchFile::NormalizeName("a\\b") &&
				  !PatchFile::NormalizeName("a:b") && !PatchFile::NormalizeName("a*") && !PatchFile::NormalizeName("a?") && !PatchFile::NormalizeName("a\"b") &&
				  !PatchFile::NormalizeName("a<b") && !PatchFile::NormalizeName("a|b") && !PatchFile::NormalizeName("name.") && !PatchFile::NormalizeName("CON") &&
				  !PatchFile::NormalizeName("nul.txt") && !PatchFile::NormalizeName(std::string(101, 'a')) && !PatchFile::NormalizeName("a\tb"),
			"invalid patch names");
		Check(PatchFile::ParseListNumber("--3--") == 3 && PatchFile::ParseListNumber("--21--") == 21 && !PatchFile::ParseListNumber("--x--") &&
				  !PatchFile::ParseListNumber("--3") && !PatchFile::ParseListNumber("3") && !PatchFile::ParseListNumber("----"),
			"--n-- list numbers");

		// Paging.
		std::vector<std::string> names;
		for (int i = 0; i < 45; ++i) {
			names.push_back(std::format("p{:02}", i));
		}
		auto page = PatchFile::MakePage(names, 1);
		Check(page.pages == 3 && page.page == 1 && page.firstNumber == 1 && page.names.size() == 20 && page.names[0] == "p00", "page 1 of 3");
		page = PatchFile::MakePage(names, 2);
		Check(page.firstNumber == 21 && page.names.size() == 20 && page.names[0] == "p20", "page 2 numbers continue at 21");
		page = PatchFile::MakePage(names, 9);
		Check(page.page == 3 && page.firstNumber == 41 && page.names.size() == 5, "a page past the end is the last page");
		Check(PatchFile::MakePage({}, 1).pages == 1 && PatchFile::MakePage({}, 1).names.empty(), "no names is one empty page");
		Check(PatchFile::ResolvePage("", 0, 3) == 1 && PatchFile::ResolvePage("", 2, 3) == 2 && PatchFile::ResolvePage("next", 0, 3) == 1 &&
				  PatchFile::ResolvePage("next", 1, 3) == 2 && PatchFile::ResolvePage("next", 3, 3) == 3 && PatchFile::ResolvePage("prev", 2, 3) == 1 &&
				  PatchFile::ResolvePage("prev", 1, 3) == 1 && PatchFile::ResolvePage("3", 1, 3) == 3 && PatchFile::ResolvePage("99", 1, 3) == 3 &&
				  PatchFile::ResolvePage("0", 1, 3) == 1 && !PatchFile::ResolvePage("last", 1, 3),
			"page arguments: next and prev stay in range");
		std::vector<std::string> unsorted{ "beta", "Alpha", "alpha2", "Gamma" };
		PatchFile::SortNames(unsorted);
		Check(unsorted == std::vector<std::string>({ "Alpha", "alpha2", "beta", "Gamma" }), "patch names sort without regard to case");
	}

	// --- Sort order, entry counting, nearby destinations (0.2.5 additions)
	{
		std::vector<std::string> names{ "A", "5", "44", "2", "11", "1", "_", "a1", "_b", "B", "__", "a" };
		PatchFile::SortNames(names);
		Check(names == std::vector<std::string>({ "_", "__", "_b", "1", "11", "2", "44", "5", "a", "A", "a1", "B" }) ||
				  names == std::vector<std::string>({ "_", "__", "_b", "1", "11", "2", "44", "5", "A", "a", "a1", "B" }),
			"sort: _ before digits, digits character by character (1 11 2 44 5), then letters without case");
		Check(PatchFile::Less("_", "1") && PatchFile::Less("1", "11") && PatchFile::Less("11", "2") && PatchFile::Less("2", "44") &&
				  PatchFile::Less("44", "5") && PatchFile::Less("5", "A") && !PatchFile::Less("A", "5") && !PatchFile::Less("a", "A") && !PatchFile::Less("A", "a"),
			"Less: the spec's example order, case-insensitive");
		Check(PatchFile::Less("_Patch", "0Patch") && PatchFile::Less("_zzz", "aaa") && PatchFile::Less("10", "9") && PatchFile::Less("a_b", "ab") == (0x2F < 'b'),
			"Less: '_' sorts as 0x2F, numbers are not 'natural'");

		const auto ref = PatchFile::ParseFormRef("edid:Foo~A.esp");
		Check(ref && ref->editorId == "Foo" && ref->plugin == "A.esp" && !PatchFile::ParseFormRef("0x1|A.esp") && PatchFile::ParseFormRef("0x12~B.esm")->localId == 0x12,
			"ParseFormRef: door argument forms");

		const auto parsed = PatchFile::Parse("Door = 0x1~A.esp|0|0|0|0x9~A.esp\n"
											"Door-Conditional = { IS:A.esp|0x1~A.esp|10|0|0|0x9~A.esp }\n"
											"Door = 0x2~A.esp|20|0|0|0x9~A.esp\n"
											"Door = 0x1~A.esp|200|0|0|0x9~A.esp\n"
											"Door = 0x1~A.esp|0|0|0|0x8~A.esp\n"
											"Door = 0x1~A.esp|300|0|0|0x9~A.esp\n"
											"Door = 0x1~A.esp|301|0|0|0x9~A.esp\n"
											"Door = edid:MyDoor~A.esp|5|0|0|0x9~A.esp\n",
			"p_DOOR.ini");
		Check(parsed.rules.size() == 8, "eight entries parsed");
		const auto sameDoor = [](const Rules::Rule& r) { return r.door.localId == 1 && r.door.plugin == "A.esp" && !r.door.IsEditorId(); };
		Check(PatchFile::CountMatching(parsed.rules, sameDoor) == 6, "entries per door count plain and conditional ones (6 for door 0x1)");
		Check(PatchFile::CountMatching(parsed.rules, [](const Rules::Rule& r) { return r.door.IsEditorId(); }) == 1, "an edid: door is its own match until the game resolves it");
		Check(PatchFile::CountMatching({}, sameDoor) == 0, "no entries");

		const auto sameDoorAndCell = [&](const Rules::Rule& r) { return sameDoor(r) && r.cell && r.cell->localId == 9; };
		auto       hits = PatchFile::Nearby("p", parsed.rules, sameDoorAndCell, { 0.0f, 100.0f, 0.0f });
		// plain, door 1, cell 9: line 1 (distance 100), line 4 (x=200: 223.6), line 6 (x=300: 316 > 300: out). Line 2 is conditional.
		PatchFile::SortNearest(hits);
		Check(hits.size() == 2 && hits[0].line == 1 && hits[1].line == 4 && hits[0].patch == "p", "nearby: plain, same door and cell, within 300");
		Check(hits.size() == 2 && std::abs(hits[0].distance - 100.0f) < 1e-3f && std::abs(hits[1].distance - std::sqrt(200.0f * 200.0f + 100.0f * 100.0f)) < 1e-2f,
			"nearby: 3D distances");
		hits = PatchFile::Nearby("p", parsed.rules, sameDoorAndCell, { 0.0f, 0.0f, 0.0f });
		PatchFile::SortNearest(hits);
		Check(hits.size() == 3 && hits[0].line == 1 && hits[1].line == 4 && hits[2].line == 6 && hits[2].distance == 300.0f, "nearby: exactly 300 counts, 301 does not");
		hits = PatchFile::Nearby("p", parsed.rules, sameDoorAndCell, { 0.0f, 0.0f, 400.0f });
		Check(hits.empty(), "nearby: height counts (3D)");
		Check(PatchFile::Distance({ 0, 0, 0 }, { 3, 4, 12 }) == 13.0f, "Distance is 3D");
		std::vector<PatchFile::Hit> unsorted{ { "b", 2, 50.0f }, { "a", 9, 10.0f }, { "c", 1, 50.0f } };
		PatchFile::SortNearest(unsorted);
		Check(unsorted[0].line == 9 && unsorted[1].line == 2 && unsorted[2].line == 1, "SortNearest: nearest first, ties keep their order");
	}

	// --- 0.4: patch name input, entry counts, list lines.
	{
		for (const char* input : { "My", "My_DOOR", "My_door", "My_DOOR.ini", "My_door.INI", "  MY_Door.Ini  ", "My_DOOR_door.ini", "My_DOOR.ini_DOOR" }) {
			const auto name = PatchFile::NormalizeName(input);
			Check(name && EqualsNoCase(*name, "My") && (*name == "My" || *name == "MY"), std::string("NormalizeName strips the suffix: ") + input);
		}
		Check(PatchFile::NormalizeName("My_DOORS") == "My_DOORS" && PatchFile::NormalizeName("Door") == "Door" && PatchFile::NormalizeName("DOOR_x") == "DOOR_x" &&
				  PatchFile::NormalizeName("my_doo") == "my_doo",
			"NormalizeName keeps names that only look like the suffix");
		Check(!PatchFile::NormalizeName("_DOOR") && !PatchFile::NormalizeName("_door.ini") && !PatchFile::NormalizeName("_DOOR_DOOR.ini"),
			"NormalizeName: nothing left after stripping is refused");
		Check(PatchFile::NormalizeName("a b_DOOR") == "a b" && PatchFile::NormalizeName("a _DOOR") == "a", "NormalizeName: spaces before the suffix go too");

		Check(PatchFile::CountEntries("") == 0 && PatchFile::CountEntries("; Door = x\n\n; comment\n") == 0, "CountEntries: none in an empty or comment-only file");
		Check(PatchFile::CountEntries("Door = a|b\nDoor-Conditional = x | a|b\n  door = c\nDOOR-CONDITIONAL = d\n") == 4, "CountEntries: both keys, any case");
		Check(PatchFile::CountEntries("Door = {\n  a|b\n}\nDoor = c\n") == 2, "CountEntries: a braced entry over several lines counts once");
		Check(PatchFile::CountEntries("Door = { a|b\n; note\nDoor = c }\nDoor = z\n") == 2, "CountEntries: lines inside braces are not entries");
		Check(PatchFile::CountEntries("Bogus = a\nnot an entry\nDoor = a\r\nDoor = b\r\n") == 2, "CountEntries: unknown keys and CRLF");

		Check(PatchFile::ListLine(3, "Mine", 5) == "3. Mine        (5 entries)", "ListLine: 8 spaces, then the count");
		Check(PatchFile::ListLine(21, "Mine", 1) == "21. Mine        (1 entry)" && PatchFile::ListLine(1, "x", 0) == "1. x        (0 entries)", "ListLine: 1 entry, 0 entries");
	}

	// --- Planner hook: the position check and the log throttles (game-free parts of Hooks.cpp's PathingDoor hook).
	{
		const float inf = std::numeric_limits<float>::infinity();
		const float nan = std::numeric_limits<float>::quiet_NaN();
		Check(PlannerGuard::PositionOk(0.0f, 0.0f, 0.0f), "planner: the origin is a usable position");
		Check(PlannerGuard::PositionOk(-5599.0f, -2898.0f, 145.0f), "planner: an ordinary exterior position is usable");
		Check(PlannerGuard::PositionOk(100000.0f, -100000.0f, -2000.0f), "planner: far from the origin but inside the world is usable");
		Check(!PlannerGuard::PositionOk(nan, 0.0f, 0.0f) && !PlannerGuard::PositionOk(0.0f, nan, 0.0f) && !PlannerGuard::PositionOk(0.0f, 0.0f, nan),
			"planner: NaN in any component is refused");
		Check(!PlannerGuard::PositionOk(inf, 0.0f, 0.0f) && !PlannerGuard::PositionOk(0.0f, -inf, 0.0f) && !PlannerGuard::PositionOk(0.0f, 0.0f, inf),
			"planner: infinity in any component is refused");
		Check(PlannerGuard::PositionOk(134217000.0f, 0.0f, 0.0f) && !PlannerGuard::PositionOk(134217728.0f, 0.0f, 0.0f) &&
				  !PlannerGuard::PositionOk(0.0f, -134217728.0f, 0.0f) && !PlannerGuard::PositionOk(1.0e30f, 0.0f, 0.0f),
			"planner: x and y must stay inside the 16-bit cell grid (32768 cells of 4096)");
		Check(PlannerGuard::PositionOk(0.0f, 0.0f, 1.0e6f) && PlannerGuard::PositionOk(0.0f, 0.0f, -1.0e6f) && !PlannerGuard::PositionOk(0.0f, 0.0f, 1.1e6f) &&
				  !PlannerGuard::PositionOk(0.0f, 0.0f, -1.0e9f),
			"planner: z limit");

		using Clock = PlannerGuard::Throttle::Clock;
		PlannerGuard::Throttle throttle;
		const auto             t0 = Clock::now();
		const auto             ten = std::chrono::seconds(10);
		Check(throttle.Allow(7, t0, ten), "throttle: the first line for a door is written");
		Check(!throttle.Allow(7, t0 + std::chrono::seconds(3), ten), "throttle: a second line within the interval is not");
		Check(throttle.Allow(8, t0 + std::chrono::seconds(3), ten), "throttle: another door has its own interval");
		Check(!throttle.Allow(7, t0 + std::chrono::milliseconds(9999), ten), "throttle: still quiet just before the interval ends");
		Check(throttle.Allow(7, t0 + ten, ten), "throttle: written again once the interval has passed");
		Check(!throttle.Allow(7, t0 + ten + std::chrono::seconds(5), ten), "throttle: the interval restarts at the line written");
		Check(throttle.Allow(7, t0 + ten + ten, ten), "throttle: and passes again 10 s later");

		PlannerGuard::Throttle once;
		Check(once.Allow(1, t0, Clock::duration::max()), "once: the first time is written");
		Check(!once.Allow(1, t0 + std::chrono::hours(1000), Clock::duration::max()) && !once.Allow(1, t0, Clock::duration::max()), "once: never again for that key");
		Check(once.Allow(2, t0, Clock::duration::max()), "once: other keys are independent");
		once.Clear();
		Check(once.Allow(1, t0, Clock::duration::max()), "once: Clear starts over");

		// 0.5: reverse-search edge filter.
		Check(PlannerGuard::DestinationIsCell(0x1234, 0, 0x1234), "reverse: an interior destination is the cell it names");
		Check(!PlannerGuard::DestinationIsCell(0x1234, 0, 0x4321), "reverse: an interior destination is not another cell");
		Check(!PlannerGuard::DestinationIsCell(0x1234, 0x4321, 0x4321), "reverse: an interior destination ignores the exterior cell");
		Check(PlannerGuard::DestinationIsCell(0, 0x77, 0x77), "reverse: an exterior destination is the exterior cell at its position");
		Check(!PlannerGuard::DestinationIsCell(0, 0x77, 0x78) && !PlannerGuard::DestinationIsCell(0, 0, 0x78), "reverse: another or unknown exterior cell is not it");
		Check(!PlannerGuard::DestinationIsCell(0, 0, 0) && !PlannerGuard::DestinationIsCell(0x1234, 0, 0), "reverse: an unknown door cell never matches");
		Check(PlannerGuard::DropReverseEdge(true, false), "reverse: the partner is redirected elsewhere -> drop the edge");
		Check(!PlannerGuard::DropReverseEdge(true, true), "reverse: the partner's redirect leads into the door's cell -> keep it");
		Check(!PlannerGuard::DropReverseEdge(false, false) && !PlannerGuard::DropReverseEdge(false, true), "reverse: the partner is not redirected -> keep it");

		// 0.5: ghost-door marks.
		using Marks = PlannerGuard::RecentMarks;
		Marks      marks;
		const auto five = std::chrono::seconds(5);
		Check(!marks.Recent(10, t0, five), "marks: nothing marked yet");
		marks.Mark(10, 99, t0);
		Check(marks.Recent(10, t0 + std::chrono::seconds(1), five) == 99u, "marks: recent, with the source that marked it");
		Check(marks.Recent(10, t0 + five, five) == 99u, "marks: still recent exactly at the window");
		Check(!marks.Recent(10, t0 + five + std::chrono::milliseconds(1), five), "marks: gone after the window");
		Check(!marks.Recent(11, t0, five), "marks: another key is not marked");
		marks.Mark(10, 55, t0 + std::chrono::seconds(10));
		Check(marks.Recent(10, t0 + std::chrono::seconds(12), five) == 55u, "marks: marking again renews it with the new source");
		marks.Mark(12, 1, t0 + std::chrono::seconds(100));
		Check(!marks.Recent(10, t0 + std::chrono::seconds(100), std::chrono::hours(1)), "marks: entries older than a minute are dropped on the next mark");
		marks.Clear();
		Check(!marks.Recent(12, t0 + std::chrono::seconds(100), five), "marks: Clear forgets everything");
	}

	// --- 0.6: selectors, numbered entries, switching entries off and on, the calendar text.
	{
		using PatchFile::ParseEntryArgs;
		using PatchFile::ParseListArgs;

		// selectors
		auto a = ParseEntryArgs("--5--");
		Check(!a.hasFile && a.entry == 5, "selector: '--5--' is entry 5 of the default file");
		a = ParseEntryArgs("--2-- --5--");
		Check(a.hasFile && a.fileNumber == 2 && a.entry == 5, "selector: '--2-- --5--' is file 2, entry 5");
		a = ParseEntryArgs("MyPatch --5--");
		Check(a.hasFile && !a.fileNumber && a.fileName == "MyPatch" && a.entry == 5, "selector: a name and an entry");
		a = ParseEntryArgs("  My Patch_DOOR.ini   --12--  ");
		Check(a.hasFile && a.fileName == "My Patch_DOOR.ini" && a.entry == 12, "selector: a name with a space, extra blanks, a _DOOR.ini suffix (stripped later)");
		a = ParseEntryArgs("MyPatch");
		Check(a.hasFile && a.fileName == "MyPatch" && !a.entry, "selector: no entry number -> none");
		a = ParseEntryArgs("");
		Check(!a.hasFile && !a.entry, "selector: nothing at all");
		a = ParseEntryArgs("--5-- --2--");
		Check(a.hasFile && a.fileNumber == 5 && a.entry == 2, "selector: the entry is always the last one");
		a = ParseEntryArgs("5");
		Check(!a.entry && a.hasFile && a.fileName == "5", "selector: a bare 5 is not an entry number");

		auto l = ParseListArgs("");
		Check(!l.hasFile && l.page.empty(), "list args: nothing");
		l = ParseListArgs("next");
		Check(!l.hasFile && l.page == "next", "list args: next");
		l = ParseListArgs("2");
		Check(!l.hasFile && l.page == "2", "list args: a bare number is a page");
		l = ParseListArgs("--3-- prev");
		Check(l.hasFile && l.fileNumber == 3 && l.page == "prev", "list args: file number and prev");
		l = ParseListArgs("MyPatch 4");
		Check(l.hasFile && l.fileName == "MyPatch" && l.page == "4", "list args: name and page");
		l = ParseListArgs("MyPatch");
		Check(l.hasFile && l.fileName == "MyPatch" && l.page.empty(), "list args: just a name");

		// numbering, with OFF entries
		const std::string file =
			"; first door\n"
			"Door = 0x1~A.esm|1|2|3|0x10~A.esm|90|0|navmesh\n"
			"\n"
			"; braced one\n"
			"Door-Conditional = {\n"
			"    IS:B.esp|\n"
			"    NOT:C.esp|\n"
			"    0x2~A.esm|4|5|6|edid:Cell~A.esm|SW\n"
			"}\n"
			"Door = 0x3~A.esm|7|8|9|0x30~A.esm\n";
		auto entries = PatchFile::ListEntries(file);
		Check(entries.size() == 3, "entries: three in the file");
		Check(entries.size() == 3 && entries[0].number == 1 && entries[0].firstLine == 2 && entries[0].lastLine == 2 && entries[0].on && entries[0].note == "first door",
			"entries: first is on line 2 with its note");
		Check(entries.size() == 3 && entries[1].conditional && entries[1].firstLine == 5 && entries[1].lastLine == 9 && entries[1].note == "braced one",
			"entries: the braced one spans lines 5-9");
		Check(entries.size() == 3 && entries[1].conditions == "IS:B.esp, NOT:C.esp" && entries[1].door == "0x2~A.esm" && entries[1].destination == "edid:Cell~A.esm" &&
				  entries[1].x == "4" && entries[1].z == "6",
			"entries: conditions and fields of the braced one");
		Check(entries.size() == 3 && entries[2].number == 3 && entries[2].firstLine == 10 && entries[2].note.empty(), "entries: the third has no note (its line above is not a comment)");
		Check(entries.size() == 3 && PatchFile::EntryLine(entries[0]) == "1. line 2  ON  Door  0x1~A.esm -> 0x10~A.esm (1, 2, 3)  ; first door",
			"entries: list line of a plain entry");
		Check(entries.size() == 3 && PatchFile::EntryLine(entries[1]) == "2. line 5  ON  Door-Conditional  0x2~A.esm -> edid:Cell~A.esm (4, 5, 6)  if IS:B.esp, NOT:C.esp  ; braced one",
			"entries: list line of a conditional entry");

		// toggling a single-line entry
		auto off1 = PatchFile::SetEntry(file, 1, std::nullopt);
		Check(off1.ok && off1.changed && !off1.nowOn, "toggle: entry 1 goes off");
		Check(off1.content.find("; first door\n;OFF Door = 0x1~A.esm|1|2|3|0x10~A.esm|90|0|navmesh\n") != std::string::npos, "toggle: the line is prefixed, the note stays");
		const auto parsedOff = PatchFile::Parse(off1.content, "t_DOOR.ini");
		Check(parsedOff.errors.empty() && parsedOff.rules.size() == 2, "toggle: the parser sees a switched-off entry as a comment (2 rules left)");
		const auto offEntries = PatchFile::ListEntries(off1.content);
		Check(offEntries.size() == 3 && !offEntries[0].on && offEntries[1].on && offEntries[2].on && offEntries[0].number == 1 && offEntries[0].firstLine == 2,
			"toggle: the off entry is still listed, same number, marked OFF");
		Check(offEntries.size() == 3 && offEntries[0].door == "0x1~A.esm" && offEntries[0].note == "first door", "toggle: an off entry keeps its fields and its note");
		Check(!offEntries.empty() && PatchFile::EntryLine(offEntries[0]) == "1. line 2  OFF  Door  0x1~A.esm -> 0x10~A.esm (1, 2, 3)  ; first door", "toggle: list line says OFF");
		const auto back1 = PatchFile::SetEntry(off1.content, 1, std::nullopt);
		Check(back1.ok && back1.changed && back1.nowOn && back1.content == file, "toggle: off then on gives the original text back");

		// a braced entry: every line
		auto off2 = PatchFile::SetEntry(file, 2, false);
		Check(off2.ok && off2.changed && !off2.nowOn, "toggle: braced entry goes off");
		Check(off2.content.find(";OFF Door-Conditional = {\n;OFF     IS:B.esp|\n;OFF     NOT:C.esp|\n;OFF     0x2~A.esm|4|5|6|edid:Cell~A.esm|SW\n;OFF }\n") != std::string::npos,
			"toggle: all five lines of the braced entry are prefixed");
		Check(off2.content.find("; braced one\n;OFF Door-Conditional") != std::string::npos, "toggle: the braced entry's note stays above it");
		const auto parsed2 = PatchFile::Parse(off2.content, "t_DOOR.ini");
		Check(parsed2.errors.empty() && parsed2.rules.size() == 2, "toggle: the parser skips every line of the off braced entry");
		const auto entries2 = PatchFile::ListEntries(off2.content);
		Check(entries2.size() == 3 && !entries2[1].on && entries2[1].firstLine == 5 && entries2[1].lastLine == 9 && entries2[1].conditions == "IS:B.esp, NOT:C.esp" &&
				  entries2[1].door == "0x2~A.esm" && entries2[2].number == 3 && entries2[2].on,
			"toggle: the off braced entry is one OFF entry, the entry after it keeps number 3");
		Check(PatchFile::SetEntry(off2.content, 2, true).content == file, "toggle: braced entry off then on is byte-identical");

		// explicit on/off, unchanged, out of range
		const auto already = PatchFile::SetEntry(file, 3, true);
		Check(already.ok && !already.changed && already.nowOn && already.content == file, "toggle: switching an on entry on changes nothing");
		const auto alreadyOff = PatchFile::SetEntry(off1.content, 1, false);
		Check(alreadyOff.ok && !alreadyOff.changed && !alreadyOff.nowOn && alreadyOff.content == off1.content, "toggle: switching an off entry off changes nothing");
		Check(!PatchFile::SetEntry(file, 0, std::nullopt).ok && !PatchFile::SetEntry(file, 4, std::nullopt).ok, "toggle: entry 0 and entry 4 of 3 don't exist");
		Check(!PatchFile::SetEntry("", 1, std::nullopt).ok, "toggle: an empty file has no entries");

		// two entries off at once keep their numbers
		const auto both = PatchFile::SetEntry(PatchFile::SetEntry(file, 1, false).content, 3, false);
		const auto bothEntries = PatchFile::ListEntries(both.content);
		Check(bothEntries.size() == 3 && !bothEntries[0].on && bothEntries[1].on && !bothEntries[2].on, "toggle: entries 1 and 3 off, 2 on");
		Check(PatchFile::Parse(both.content, "t_DOOR.ini").rules.size() == 1, "toggle: one rule left");

		// CRLF line endings and a BOM are kept
		const std::string crlf = "\xEF\xBB\xBF; note\r\nDoor = 0x1~A.esm|1|2|3|0x10~A.esm\r\nDoor-Conditional = {\r\n  IS:A.esp|\r\n  0x2~A.esm|1|2|3|0x10~A.esm\r\n}\r\n";
		const auto crlfOff = PatchFile::SetEntry(crlf, 1, false);
		Check(crlfOff.content == "\xEF\xBB\xBF; note\r\n;OFF Door = 0x1~A.esm|1|2|3|0x10~A.esm\r\nDoor-Conditional = {\r\n  IS:A.esp|\r\n  0x2~A.esm|1|2|3|0x10~A.esm\r\n}\r\n",
			"toggle: CRLF kept, the BOM stays first");
		Check(PatchFile::SetEntry(crlfOff.content, 1, true).content == crlf, "toggle: CRLF text round-trips");
		const auto bomFirst = PatchFile::SetEntry("\xEF\xBB\xBF" "Door = 0x1~A.esm|1|2|3|0x10~A.esm\n", 1, false);
		Check(bomFirst.content == "\xEF\xBB\xBF;OFF Door = 0x1~A.esm|1|2|3|0x10~A.esm\n", "toggle: an entry on the very first line goes off after the BOM");
		Check(PatchFile::ListEntries(bomFirst.content).size() == 1 && !PatchFile::ListEntries(bomFirst.content)[0].on, "toggle: and is listed OFF");
		const auto noEol = PatchFile::SetEntry("Door = 0x1~A.esm|1|2|3|0x10~A.esm", 1, false);
		Check(noEol.content == ";OFF Door = 0x1~A.esm|1|2|3|0x10~A.esm", "toggle: a last line without a newline");

		// a comment inside an entry's braces survives both ways; a blank line too
		const std::string inner = "Door = {\n  0x1~A.esm|1|2|3|\n\n  ; where to\n  0x10~A.esm\n}\nDoor = 0x2~A.esm|1|2|3|0x10~A.esm\n";
		const auto innerOff = PatchFile::SetEntry(inner, 1, false);
		const auto innerEntries = PatchFile::ListEntries(innerOff.content);
		Check(innerEntries.size() == 2 && !innerEntries[0].on && innerEntries[0].lastLine == 6 && innerEntries[1].on && innerEntries[1].firstLine == 7,
			"toggle: blank and comment lines inside the braces are part of the off entry");
		Check(PatchFile::SetEntry(innerOff.content, 1, true).content == inner, "toggle: and round-trip");

		// junk is not an entry; a note is only the line directly above
		const std::string junk = "; a\n\nnot an entry\nDoor = 0x1~A.esm|1|2|3|0x10~A.esm\n;OFF ; just a comment\nBogus = 1\n;OFF Door = 0x2~A.esm|4|5|6|0x20~A.esm\n";
		const auto junkEntries = PatchFile::ListEntries(junk);
		Check(junkEntries.size() == 2 && junkEntries[0].note.empty() && junkEntries[0].firstLine == 4 && !junkEntries[1].on && junkEntries[1].firstLine == 7 && junkEntries[1].note.empty(),
			"entries: junk lines are skipped and blank lines or other lines end a note");
		const std::string unreadable = "Door = 0x1~A.esm|1|2\nDoor-Conditional = {\n IS:A.esp|\n";
		const auto bad = PatchFile::ListEntries(unreadable);
		Check(bad.size() == 2 && !bad[0].valid && !bad[1].valid, "entries: too few fields, or an open brace, are listed but unreadable");
		Check(!bad.empty() && PatchFile::EntryLine(bad[0]) == "1. line 1  ON  Door  (cannot be read; see 'dr reload')", "entries: list line of an unreadable entry");

		// the game's calendar
		Check(PatchFile::FormatGameTime(14.0833f, 17.0f, 7, 201) == "14:05, 17 Last Seed, 4E 201", "time: 14:05, 17 Last Seed, 4E 201");
		Check(PatchFile::FormatGameTime(0.0f, 1.0f, 0, 201) == "00:00, 1 Morning Star, 4E 201", "time: midnight on the 1st of Morning Star");
		Check(PatchFile::FormatGameTime(23.999f, 31.0f, 11, 202) == "23:59, 31 Evening Star, 4E 202", "time: the last minute of the year");
		Check(PatchFile::FormatGameTime(12.5f, 8.0f, 99, 201) == "12:30, 8 Evening Star, 4E 201", "time: an impossible month is clamped");
	}

	// --- 0.7: named fields in patch entries (who:, prompt:).
	{
		const auto one = [](std::string_view a_line) { return PatchFile::Parse(a_line, "n_DOOR.ini"); };
		const std::string head = "Door = 0x1~A.esm|1|2|3|0x10~A.esm";

		auto r = one(head + "\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kAll && !r.rules[0].prompt, "named: no named field means who all, no prompt");
		r = one(head + "|||who:npcs\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs && r.rules[0].placement == Rules::Placement::kNavmesh && !r.rules[0].angleDegrees,
			"named: who:npcs after empty positional fields");
		r = one(head + "|N|-10|safe|who:player\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer && r.rules[0].placement == Rules::Placement::kSafe &&
				r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 0.0f && r.rules[0].tiltDegrees == -10.0f,
			"named: who:player after all eight positional fields");
		r = one(head + "|who:player\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer, "named: right after the destination");
		r = one(head + "|  WHO :  NPCs  \n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs, "named: key and value ignore case and spaces");
		r = one(head + "|prompt: Go down to the cellar |who:npcs\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs && r.rules[0].prompt && *r.rules[0].prompt == "Go down to the cellar",
			"named: prompt is stored (trimmed), any order");
		r = one(head + "|who:player|prompt:Hi\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer && r.rules[0].prompt && *r.rules[0].prompt == "Hi", "named: who then prompt");
		r = one(head + "|prompt:\n");
		Check(r.errors.empty() && r.rules.size() == 1 && !r.rules[0].prompt, "named: an empty prompt is no prompt");
		r = one(head + "|who:npcs|\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs, "named: a trailing '|' is ignored");
		r = one("Door-Conditional = IS:A.esp|" + head.substr(7) + "|who:npcs\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs && !r.rules[0].whenText.empty(), "named: with a condition");
		r = one("Door = {\n  0x1~A.esm|1|2|3|0x10~A.esm|||\n  ; who it is for\n  who:npcs\n}\nDoor = 0x2~A.esm|1|2|3|0x10~A.esm\n");
		Check(r.errors.empty() && r.rules.size() == 2 && r.rules[0].who == Rules::Who::kNpcs && r.rules[1].who == Rules::Who::kAll, "named: in a multi-line brace entry");
		r = one("Door = { 0x1~A.esm|1|2|3|0x10~A.esm|who:player }\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer, "named: in a one-line brace entry");

		r = one(head + "|who:everyone\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("who must be all, player or npcs") != std::string::npos, "named: a bad who value is an error");
		r = one(head + "|foo:bar\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("unknown named field 'foo:'") != std::string::npos, "named: an unknown key is an error");
		r = one(head + "|who:npcs|who:player\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("twice") != std::string::npos, "named: who twice is an error");
		r = one(head + "|prompt:a|prompt:b\n");
		Check(r.rules.empty() && r.errors.size() == 1, "named: prompt twice is an error");
		r = one(head + "|who:npcs|N\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("must be last") != std::string::npos, "named: a positional field after a named one is an error");
		r = one("Door = 0x1~A.esm|1|2|3|who:npcs\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("destination") != std::string::npos, "named: the destination can't be replaced by a named field");
		r = one(head + "|N|0|safe|extra\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("got 9 field(s)") != std::string::npos, "named: a ninth positional field is still an error");
		r = one(head + "|angle:5\n");
		Check(r.rules.empty() && r.errors.size() == 1, "named: unknown key angle: is an error, not an angle");
		r = one(head + "|nope\n");
		Check(r.rules.empty() && r.errors.size() == 1, "named: a sixth field that is not an angle is still an error");

		// what the game writes
		PatchFile::EntryFields f;
		f.door = "0x1~A.esm";
		f.cell = "0x10~A.esm";
		f.x = 1; f.y = 2; f.z = 3; f.angle = 90; f.tilt = 0;
		const auto plain = PatchFile::FormatEntry(f);
		Check(plain == "Door = 0x1~A.esm|1.00|2.00|3.00|0x10~A.esm|90.00|0.00|navmesh", "format: who all writes no who field");
		f.who = "npcs";
		Check(PatchFile::FormatEntry(f) == plain + "|who:npcs", "format: who npcs is written last");
		f.who = "player";
		Check(PatchFile::FormatEntry(f) == plain + "|who:player", "format: who player is written last");
		const auto back = one(PatchFile::FormatEntry(f) + "\n");
		Check(back.errors.empty() && back.rules.size() == 1 && back.rules[0].who == Rules::Who::kPlayer && back.rules[0].angleDegrees && *back.rules[0].angleDegrees == 90.0f,
			"format: what is written parses back");
		const auto listed = PatchFile::ListEntries(PatchFile::FormatEntry(f) + "\n");
		Check(listed.size() == 1 && listed[0].valid && listed[0].door == "0x1~A.esm" && listed[0].destination == "0x10~A.esm", "format: list-entries still reads an entry with who");
	}

	// --- 0.8: Door-Navmesh entries.
	{
		const auto one = [](std::string_view a_text) { return PatchFile::Parse(a_text, "nav_DOOR.ini"); };
		const std::string good = "Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:USSEP.esp";

		auto r = one(good + "\n");
		Check(r.errors.empty() && r.rules.size() == 1, "navmesh: the basic entry parses");
		if (r.rules.size() == 1) {
			const auto& rule = r.rules[0];
			Check(rule.navmesh && rule.navmesh->mesh.localId == 0x7A2B1 && rule.navmesh->mesh.plugin == "Skyrim.esm" && rule.navmesh->triangle == 12 &&
					  rule.navmesh->winner == "USSEP.esp",
				"navmesh: navmesh, triangle and winner are read");
			Check(rule.door.localId == 0x16072 && rule.door.plugin == "Skyrim.esm" && !rule.cell && !rule.world, "navmesh: the door is read; there is no cell or worldspace");
			Check(rule.ini && rule.index == 1 && rule.placement == Rules::Placement::kNavmesh && rule.who == Rules::Who::kAll && !rule.angleDegrees && !rule.compassDegrees &&
					  rule.tiltDegrees == 0.0f && !rule.prompt && rule.whenText.empty(),
				"navmesh: defaults (placement navmesh, who all, no angle)");
		}

		// The same optionals as Door: angle number or compass letter, tilt, placement, then named fields in any order.
		r = one(good + "|90|-10|safe\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].angleDegrees && *r.rules[0].angleDegrees == 90.0f && r.rules[0].tiltDegrees == -10.0f &&
				  r.rules[0].placement == Rules::Placement::kSafe,
			"navmesh: angle, tilt and placement follow winner");
		r = one(good + "|SW\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 225.0f, "navmesh: a compass letter is an angle");
		r = one(good + "||5|exact\n");
		Check(r.errors.empty() && r.rules.size() == 1 && !r.rules[0].angleDegrees && r.rules[0].tiltDegrees == 5.0f && r.rules[0].placement == Rules::Placement::kExact,
			"navmesh: an empty angle is skipped");
		r = one(good + "|who:npcs\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kNpcs && !r.rules[0].angleDegrees, "navmesh: who right after winner");
		r = one(good + "|N|0|ground|prompt: Down we go |who:player\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer && r.rules[0].prompt && *r.rules[0].prompt == "Down we go" &&
				  r.rules[0].placement == Rules::Placement::kGround && r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 0.0f,
			"navmesh: all optionals and both named fields in any order");
		r = one("DOOR-NAVMESH =  0x1 ~ A.esm | edid:Mesh_1 ~ B.esp | 0 | WINNER : C.esl \n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].door.localId == 1 && r.rules[0].navmesh && r.rules[0].navmesh->mesh.IsEditorId() &&
				  r.rules[0].navmesh->mesh.editorId == "Mesh_1" && r.rules[0].navmesh->triangle == 0 && r.rules[0].navmesh->winner == "C.esl",
			"navmesh: key, spaces and case are tolerated; an editor ID navmesh and triangle 0 parse");
		r = one("Door-Navmesh = edid:MyDoor~A.esp|0x5~A.esm|65534|winner:A.esm\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].door.IsEditorId() && r.rules[0].navmesh->triangle == 65534, "navmesh: an editor ID door; the highest triangle");

		// Braces and several lines, as for Door.
		r = one("Door-Navmesh = {\n  0x16072~Skyrim.esm|\n  ; the navmesh in front of the door\n  0x7A2B1~Skyrim.esm|12|\n  winner:USSEP.esp|\n  SE|0|safe\n  |who:npcs\n}\n" + good + "\n");
		Check(r.errors.empty() && r.rules.size() == 2 && r.rules[0].index == 1 && r.rules[1].index == 9 && r.rules[0].placement == Rules::Placement::kSafe &&
				  r.rules[0].who == Rules::Who::kNpcs && r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 135.0f && r.rules[0].navmesh && r.rules[0].navmesh->triangle == 12,
			"navmesh: a braced multi-line entry, comments inside, and the next entry's line number");
		r = one("Door-Navmesh = { 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|3|winner:A.esp|who:player }\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].who == Rules::Who::kPlayer, "navmesh: a one-line brace entry");

		// Errors: winner is required, and everything else that is malformed.
		const auto fails = [&](std::string_view a_text, std::string_view a_what) {
			const auto e = one(std::string(a_text) + "\n");
			return e.rules.empty() && e.errors.size() == 1 && e.errors[0].find(a_what) != std::string::npos;
		};
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12", "winner:<plugin> field is required"), "navmesh: a missing winner is an error (3 fields)");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|90", "winner:<plugin> field is required"), "navmesh: an angle where winner belongs is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|who:npcs", "winner:<plugin> field is required"), "navmesh: a named field other than winner in its place is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|who:npcs|winner:A.esp", "winner:<plugin> field is required"), "navmesh: winner can't come after other fields");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:", "winner must be a plugin file name"), "navmesh: an empty winner is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:USSEP", "winner must be a plugin file name"), "navmesh: a winner without .esp/.esm/.esl is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|winner:B.esp", "unknown named field 'winner:'"), "navmesh: winner twice is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|twelve|winner:A.esp", "triangle must be a whole number"), "navmesh: a non-numeric triangle is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|-1|winner:A.esp", "triangle must be a whole number"), "navmesh: a negative triangle is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|65535|winner:A.esp", "triangle must be a whole number from 0 to 65534"), "navmesh: triangle 65535 is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|1.5|winner:A.esp", "triangle must be a whole number"), "navmesh: a fractional triangle is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1|12|winner:A.esp", "navmesh must be"), "navmesh: a navmesh without a plugin is an error");
		Check(fails("Door-Navmesh = 0x16072|0x7A2B1~Skyrim.esm|12|winner:A.esp", "door must be"), "navmesh: a door without a plugin is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|nope", "angle must be"), "navmesh: a bad angle is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|N|0|fly", "placement must be"), "navmesh: a bad placement is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|N|0|safe|extra", "too many fields"), "navmesh: a fourth optional positional field is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|who:npcs|N", "must be last"), "navmesh: a positional field after a named one is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|who:everyone", "who must be all, player or npcs"), "navmesh: a bad who is an error");
		Check(fails("Door-Navmesh = IS:A.esp|0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp", "doesn't support conditions"), "navmesh: conditions are not supported (for now)");
		Check(fails("Door-Navmesh = ", "winner:<plugin> field is required"), "navmesh: an empty entry is an error");
		Check(fails("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|0x5~A.esm|1|2", "angle must be"), "navmesh: a Door's fields are not a Door-Navmesh's");

		// Door and Door-Navmesh in one file, each with its own line; a bad one doesn't stop the others.
		r = one("Door = 0x1~A.esm|1|2|3|0x10~A.esm\nDoor-Navmesh = 0x2~A.esm|0x3~A.esm|1|90\nDoor-Navmesh = 0x4~A.esm|0x3~A.esm|1|winner:A.esm\n");
		Check(r.rules.size() == 2 && r.errors.size() == 1 && r.errors[0].find("nav_DOOR.ini line 2") != std::string::npos && r.rules[1].index == 3 && r.rules[1].navmesh,
			"navmesh: mixed with Door entries; the error names its line");
		r = one("Door-Conditional = IS:A.esp|0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp\n");
		Check(r.rules.empty() && r.errors.size() == 1, "navmesh: Door-Conditional doesn't take navmesh fields");

		// What is printed for the author, and what the entry list shows.
		Check(PatchFile::NavmeshFragment("0x7A2B1~Skyrim.esm", 12, "USSEP.esp") == "navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner: USSEP.esp)", "navmesh: the paste-ready fragment");
		Check(PatchFile::NavmeshFields("0x7A2B1~Skyrim.esm", 12, "USSEP.esp") == "0x7A2B1~Skyrim.esm|12|winner:USSEP.esp", "navmesh: the paste-ready entry fields");
		const auto pasted = one("Door-Navmesh = 0x1~A.esm|" + PatchFile::NavmeshFields("0x7A2B1~Skyrim.esm", 12, "USSEP.esp") + "\n");
		Check(pasted.errors.empty() && pasted.rules.size() == 1 && pasted.rules[0].navmesh && pasted.rules[0].navmesh->triangle == 12, "navmesh: the pasted fields parse");

		const std::string file = "; the cellar door\nDoor-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:USSEP.esp|SE\nDoor = 0x1~A.esm|1|2|3|0x10~A.esm\n"
								 "Door-Navmesh = {\n 0x2~A.esm|\n 0x3~A.esm|7|winner:B.esp\n}\nDoor-Navmesh = 0x2~A.esm|nonsense\n";
		const auto entries = PatchFile::ListEntries(file);
		Check(PatchFile::CountEntries(file) == 4 && entries.size() == 4, "navmesh: CountEntries and ListEntries count Door-Navmesh entries");
		if (entries.size() == 4) {
			Check(entries[0].navmesh && !entries[0].conditional && entries[0].valid && entries[0].note == "the cellar door" && entries[0].door == "0x16072~Skyrim.esm",
				"navmesh: ListEntries marks the entry");
			Check(PatchFile::EntryLine(entries[0]) == "1. line 2  ON  Door-Navmesh  0x16072~Skyrim.esm -> navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner: USSEP.esp)  ; the cellar door",
				"navmesh: EntryLine shows navmesh, triangle and winner");
			Check(!entries[1].navmesh && entries[1].valid, "navmesh: a Door entry is not marked");
			Check(entries[2].navmesh && entries[2].valid && PatchFile::EntryLine(entries[2]) == "3. line 4  ON  Door-Navmesh  0x2~A.esm -> navmesh 0x3~A.esm triangle 7 (winner: B.esp)",
				"navmesh: a braced Door-Navmesh is listed");
			Check(entries[3].navmesh && !entries[3].valid && PatchFile::EntryLine(entries[3]).find("cannot be read") != std::string::npos, "navmesh: an unreadable one says so");
		}
		const auto off = PatchFile::SetEntry(file, 1, false);
		Check(off.ok && off.changed && off.content.find(";OFF Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:USSEP.esp|SE\n") != std::string::npos,
			"navmesh: an entry can be switched off");
		const auto offParsed = one(off.content);
		Check(offParsed.rules.size() == 2 && offParsed.errors.size() == 1, "navmesh: a switched-off entry is a comment to the parser");
		const auto back = PatchFile::SetEntry(off.content, 1, true);
		Check(back.ok && back.changed && back.content == file, "navmesh: switching it back on restores the file");

		// dr check: a pending navmesh entry is a note, an invalid one a problem.
		Checks::Input input;
		Checks::Entry pending;
		pending.file = "nav_DOOR.ini"; pending.line = 2; pending.doorToken = "0x16072~Skyrim.esm"; pending.state = Checks::State::kPending;
		pending.navPending = "navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner USSEP.esp)";
		Checks::Entry invalid;
		invalid.file = "nav_DOOR.ini"; invalid.line = 3; invalid.doorToken = "0x16073~Skyrim.esm"; invalid.state = Checks::State::kInvalid;
		invalid.reason = "navmesh 0x7A2B1~Skyrim.esm is overridden by X.esp (winner must be Y.esp); its triangles may be renumbered";
		input.entries = { pending, invalid };
		const auto checked = Checks::Run(input);
		Check(checked.entries == 2 && checked.notes == 1 && checked.problems == 1 && checked.lines.size() == 2 &&
				  checked.lines[0].text.find("navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner USSEP.esp)") != std::string::npos && checked.lines[0].text.find("hasn't been checked") == std::string::npos &&
				  checked.lines[0].text.find("haven't been checked") != std::string::npos &&
				  checked.lines[1].text.find("is overridden by X.esp (winner must be Y.esp)") != std::string::npos,
			"navmesh: dr check notes a pending entry and reports a failed one");
	}

	// --- 0.7: patch checks (the game-free analysis).
	{
		// Cells: 1 an exterior (Tamriel's grid cell), 100 interior "Inn", 200 interior "Cellar", 300 interior "Shop", 5 and 6 exteriors.
		// Doors: 10 (in cell 1) leads into the Inn; its counterpart 11 stands in the Inn and leads back to cell 1.
		//        12 (in cell 6) is a second way into the Inn; its counterpart 13 stands in the Inn.
		//        20 (in cell 5) leads into the Cellar; its counterpart 21 stands in the Cellar. 30/31 are Shop <-> cell 5.
		Checks::DoorMap map;
		const auto      add = [&](std::uint32_t id, std::uint32_t cell, bool cellInterior, std::uint32_t linked, std::uint32_t dest, bool destInterior, bool mutual = true) {
            Checks::DoorRec r;
            r.id = id; r.cell = cell; r.cellInterior = cellInterior; r.linked = linked; r.dest = dest; r.destInterior = destInterior; r.mutual = mutual;
            map.doors.emplace(id, r);
            ++map.considered;
		};
		add(10, 1, false, 11, 100, true);
		add(11, 100, true, 10, 1, false);
		add(12, 6, false, 13, 100, true);
		add(13, 100, true, 12, 6, false);
		add(20, 5, false, 21, 200, true);
		add(21, 200, true, 20, 5, false);
		add(30, 5, false, 31, 300, true);
		add(31, 300, true, 30, 5, false);
		map.Index();
		Check(map.intoCell[100].size() == 2 && map.intoCell[200].size() == 1 && !map.intoCell.contains(1), "checks: the door map indexes interior destinations");
		Check(map.inCell[100] == 2 && map.inCell[1] == 1 && !map.inCell.contains(999), "checks: and the doors standing in each cell");

		const std::map<std::uint32_t, std::string> cells{ { 1, "WhiterunExt" }, { 100, "Inn" }, { 200, "Cellar" }, { 300, "Shop" } };
		const auto names = [&](Checks::Input& a_in) {
			a_in.map = &map;
			a_in.cellName = [&](std::uint32_t id) { return cells.at(id); };
			a_in.doorName = [](std::uint32_t id) { return std::format("0x{:X}~T.esm", id); };
		};
		const auto entry = [](std::uint32_t door, Rules::Who who, std::uint32_t destInterior, std::string destName) {
			Checks::Entry e;
			e.file = "T_DOOR.ini";
			e.line = 7;
			e.doorId = door;
			e.doorToken = std::format("0x{:X}~T.esm", door);
			e.who = who;
			e.destInterior = destInterior;
			e.destName = std::move(destName);
			e.destDoors = 3;
			return e;
		};
		const auto redirect = [](std::uint32_t door, Rules::Who who, std::uint32_t dest) { return Checks::Redirect{ door, who, dest }; };
		const auto problemsOf = [](const Checks::Result& r) {
			std::string text;
			for (const auto& l : r.lines) {
				text += l.text + "\n";
			}
			return text;
		};

		// (a) the last way into the Inn is door 12 only if 10 is redirected: with 12 still leading in, nothing is orphaned
		{
			Checks::Input in;
			names(in);
			in.redirects[10] = redirect(10, Rules::Who::kAll, 200);
			in.entries.push_back(entry(10, Rules::Who::kAll, 200, "Cellar"));
			auto r = Checks::Run(in);
			Check(r.entries == 1 && r.problems == 0, "checks a: door 12 still leads into the Inn, so redirecting door 10 orphans nothing");
			Check(Checks::WaysInto(in, 100, true) == 1 && Checks::WaysInto(in, 100, false) == 1, "checks a: one way into the Inn is left for both");

			// both ways redirected away for everyone: door 12's entry is now the last way
			in.redirects[12] = redirect(12, Rules::Who::kAll, 300);
			in.entries.push_back(entry(12, Rules::Who::kAll, 300, "Shop"));
			r = Checks::Run(in);
			Check(Checks::WaysInto(in, 100, true) == 0 && Checks::WaysInto(in, 100, false) == 0, "checks a: no way into the Inn for anyone");
			Check(r.problems == 2 && r.lines[0].kind == Checks::Kind::kProblem, "checks a: both entries are reported");
			Check(r.lines[0].text ==
					"DR: T_DOOR.ini line 7: door 0xA~T.esm was the last way into Inn: nothing leads there any more (both). Its residents can't get home. Add an entry that leads into Inn (for example a return door).",
				"checks a: the exact text, both");
		}
		{
			// player-only: NPCs still use the vanilla doors
			Checks::Input in;
			names(in);
			in.redirects[10] = redirect(10, Rules::Who::kPlayer, 200);
			in.redirects[12] = redirect(12, Rules::Who::kPlayer, 300);
			in.entries.push_back(entry(12, Rules::Who::kPlayer, 300, "Shop"));
			auto r = Checks::Run(in);
			Check(Checks::WaysInto(in, 100, true) == 0 && Checks::WaysInto(in, 100, false) == 2, "checks a: player-only entries leave both doors for NPCs");
			Check(r.problems == 1 && r.lines[0].text.find("(player). Its residents") != std::string::npos, "checks a: only the player is cut off");

			// npcs-only
			in.redirects[10] = redirect(10, Rules::Who::kNpcs, 200);
			in.redirects[12] = redirect(12, Rules::Who::kNpcs, 300);
			in.entries[0] = entry(12, Rules::Who::kNpcs, 300, "Shop");
			r = Checks::Run(in);
			Check(r.problems == 1 && r.lines[0].text.find("(NPCs). Its residents") != std::string::npos, "checks a: only NPCs are cut off");

			// a mixed set: the player is cut off by an 'all' entry, the second door redirected for npcs only
			in.redirects[10] = redirect(10, Rules::Who::kAll, 200);
			in.redirects[12] = redirect(12, Rules::Who::kNpcs, 300);
			Check(Checks::WaysInto(in, 100, true) == 1 && Checks::WaysInto(in, 100, false) == 0, "checks a: door 12 stays a way for the player when its entry is npcs-only");
		}
		{
			// another door redirected INTO the Inn is a way (even one that isn't in the map)
			Checks::Input in;
			names(in);
			in.redirects[10] = redirect(10, Rules::Who::kAll, 200);
			in.redirects[12] = redirect(12, Rules::Who::kAll, 300);
			in.redirects[999] = redirect(999, Rules::Who::kAll, 100);
			in.redirects[30] = redirect(30, Rules::Who::kPlayer, 100);  // a known door whose vanilla link is elsewhere, redirected into the Inn for the player
			in.entries.push_back(entry(12, Rules::Who::kAll, 300, "Shop"));
			const auto r = Checks::Run(in);
			Check(Checks::WaysInto(in, 100, true) == 2 && Checks::WaysInto(in, 100, false) == 1, "checks a: redirects into the Inn count for the audience they apply to");
			Check(r.problems == 0, "checks a: so door 12's entry orphans nothing");
			// a redirect to the same cell is no change
			in.redirects.clear();
			in.redirects[10] = redirect(10, Rules::Who::kAll, 100);
			in.entries.clear();
			in.entries.push_back(entry(10, Rules::Who::kAll, 100, "Inn"));
			Check(Checks::Run(in).problems == 0, "checks a: an entry that leads into the same interior orphans nothing");
		}
		{
			// an exterior vanilla destination, an unknown door and a pending entry are not checked for (a)
			Checks::Input in;
			names(in);
			in.redirects[11] = redirect(11, Rules::Who::kAll, 300);
			in.entries.push_back(entry(11, Rules::Who::kAll, 300, "Shop"));
			in.entries.push_back(entry(555, Rules::Who::kAll, 300, "Shop"));
			Check(Checks::Run(in).problems == 0, "checks a: a door that leads outside, or isn't in the map, has no interior to orphan");
		}

		// (b) no door out
		{
			Checks::Input in;
			names(in);
			in.redirects[20] = redirect(20, Rules::Who::kAll, 300);
			auto e = entry(20, Rules::Who::kAll, 300, "Shop");
			e.destDoors = 0;
			in.entries.push_back(e);
			auto r = Checks::Run(in);
			bool found = false;
			for (const auto& l : r.lines) {
				found = found || l.text == "DR: T_DOOR.ini line 7: destination Shop has no door out.";
			}
			Check(found, "checks b: a destination with no load door is a problem");
			Check(problemsOf(r).find("destination Shop has no door out.") != std::string::npos, "checks b: the exact text");
			in.entries[0].destDoors = std::nullopt;
			Check(problemsOf(Checks::Run(in)).find("no door out") == std::string::npos, "checks b: an unknown door count (cell not loaded) is not a problem");
			in.entries[0].destDoors = 1;
			Check(problemsOf(Checks::Run(in)).find("no door out") == std::string::npos, "checks b: one door is enough");
			in.entries[0].destInterior = 0;  // an exterior destination
			in.entries[0].destDoors = 0;
			Check(problemsOf(Checks::Run(in)).find("no door out") == std::string::npos, "checks b: only interiors are checked");
		}

		// (c) the way back
		{
			Checks::Input in;
			names(in);
			in.redirects[10] = redirect(10, Rules::Who::kAll, 200);
			in.redirects[12] = redirect(12, Rules::Who::kAll, 200);  // keeps the Inn from being orphaned? no: only 10 and 12 lead in, both gone
			in.entries.push_back(entry(10, Rules::Who::kAll, 200, "Cellar"));
			auto r = Checks::Run(in);
			bool note = false;
			for (const auto& l : r.lines) {
				note = note || (l.kind == Checks::Kind::kNote &&
								l.text == "DR: T_DOOR.ini line 7: the way back from Inn (door 0xB~T.esm) still comes out at 0xA~T.esm, which now leads to Cellar. Consider an entry for 0xB~T.esm too.");
			}
			Check(note, "checks c: the exact note about the way back");
			// once per pair: a second active entry for the same door (or its twin) says nothing more
			in.entries.push_back(entry(10, Rules::Who::kAll, 200, "Cellar"));
			r = Checks::Run(in);
			Check(std::ranges::count_if(r.lines, [](const Checks::Line& l) { return l.kind == Checks::Kind::kNote; }) == 1, "checks c: only once per door pair");
			// the way back has an entry of its own
			in.entries.clear();
			in.entries.push_back(entry(10, Rules::Who::kAll, 200, "Cellar"));
			in.redirects[11] = redirect(11, Rules::Who::kAll, 300);
			r = Checks::Run(in);
			Check(std::ranges::none_of(r.lines, [](const Checks::Line& l) { return l.kind == Checks::Kind::kNote; }), "checks c: no note when the way back has its own entry");
			// not mutual: the counterpart does not lead back to this door
			map.doors[10].mutual = false;
			in.redirects.erase(11);
			r = Checks::Run(in);
			Check(std::ranges::none_of(r.lines, [](const Checks::Line& l) { return l.kind == Checks::Kind::kNote; }), "checks c: no note when the counterpart leads somewhere else");
			map.doors[10].mutual = true;
			// a note is not a problem, and the summary counts both
			in.redirects[11] = redirect(11, Rules::Who::kAll, 300);
			in.redirects.erase(11);
			r = Checks::Run(in);
			Check(r.notes == 1 && r.Summary().starts_with("DR: Checked 1 entries: ") && r.Summary().ends_with("note(s)."), "checks c: the summary line");
		}

		// (d) exterior cell mismatch
		{
			Checks::Input in;
			names(in);
			auto e = entry(555, Rules::Who::kAll, 0, "Tamriel");
			e.namesCell = true;
			e.cellName = "WhiterunExt";
			e.cellGrid = Checks::Grid{ 5, -12 };
			e.positionGrid = Checks::Grid{ 6, -12 };
			in.entries.push_back(e);
			auto r = Checks::Run(in);
			Check(r.problems == 1 && r.lines[0].text.starts_with("DR: T_DOOR.ini line 7: names cell WhiterunExt but its position is in cell 6,-12"), "checks d: a position outside the named cell is a problem");
			in.entries[0].positionGrid = Checks::Grid{ 5, -12 };
			Check(Checks::Run(in).lines.empty(), "checks d: the same cell is fine");
			in.entries[0].cellGrid = std::nullopt;
			r = Checks::Run(in);
			Check(r.problems == 0 && r.notes == 1 && r.lines[0].text.find("couldn't be checked") != std::string::npos, "checks d: an unknown cell is a note that it couldn't be checked");
		}

		// (e) invalid and pending entries; shadowed entries; JSON rule names
		{
			Checks::Input in;
			names(in);
			Checks::Entry bad;
			bad.file = "T_DOOR.ini";
			bad.line = 3;
			bad.state = Checks::State::kInvalid;
			bad.reason = "door 0x1~Gone.esm: plugin not loaded";
			in.entries.push_back(bad);
			Checks::Entry wait;
			wait.file = "T_DOOR.ini";
			wait.line = 4;
			wait.doorToken = "0x5~T.esm";
			wait.destCellToken = "0x9731~Skyrim.esm";
			wait.state = Checks::State::kPending;
			in.entries.push_back(wait);
			Checks::Entry json;
			json.file = "x.json";
			json.ini = false;
			json.line = 2;
			json.state = Checks::State::kInvalid;
			json.reason = "destination not found";
			in.entries.push_back(json);
			const auto r = Checks::Run(in);
			Check(r.entries == 3 && r.problems == 2 && r.notes == 1, "checks e: invalid entries are problems, a pending one is a note");
			Check(r.lines[0].text == "DR: T_DOOR.ini line 3: entry is not used: door 0x1~Gone.esm: plugin not loaded", "checks e: the invalid text");
			Check(r.lines[1].kind == Checks::Kind::kNote && r.lines[1].text.find("0x9731~Skyrim.esm hasn't loaded yet") != std::string::npos, "checks e: the pending text names the cell");
			Check(r.lines[2].text.starts_with("DR: x.json rule 2: "), "checks e: a JSON entry is 'rule n'");
			Check(r.Summary() == "DR: Checked 3 entries: 2 problem(s), 1 note(s).", "checks: the summary line");

			// a shadowed entry (file mode) is checked for its destination, not for orphans
			Checks::Input shadow;
			names(shadow);
			shadow.redirects[12] = redirect(12, Rules::Who::kAll, 300);
			shadow.redirects[10] = redirect(10, Rules::Who::kAll, 300);
			auto s = entry(10, Rules::Who::kAll, 200, "Cellar");
			s.state = Checks::State::kShadowed;
			s.destDoors = 0;
			shadow.entries.push_back(s);
			const auto rs = Checks::Run(shadow);
			Check(rs.problems == 1 && problemsOf(rs).find("no door out") != std::string::npos && problemsOf(rs).find("last way") == std::string::npos,
				"checks: a shadowed entry gets the destination checks only");
		}

		Check(Checks::NoticeText(3) == "DR: DoorRedirect found 3 problem(s) in patch files. Run 'dr check' in the console.", "checks: the notification text");
		Checks::Input none;
		Check(Checks::Run(none).entries == 0 && Checks::Run(none).Summary() == "DR: Checked 0 entries: 0 problem(s), 0 note(s).", "checks: nothing to check");
	}

	// --- Supported game versions (user decision 2026-12-11: exactly 1.6.1170 and 1.7.104).
	{
		Check(GameSupport::IsSupported({ 1, 7, 104, 0 }) && GameSupport::IsSupported({ 1, 6, 1170, 0 }), "game: 1.7.104 and 1.6.1170 are supported");
		Check(!GameSupport::IsSupported({ 1, 6, 1179, 0 }) && !GameSupport::IsSupported({ 1, 6, 1130, 0 }) && !GameSupport::IsSupported({ 1, 7, 99, 0 }) &&
				!GameSupport::IsSupported({ 1, 5, 97, 0 }) && !GameSupport::IsSupported({ 1, 4, 15, 0 }),
			"game: other AE, SE and VR versions are not");
		Check(!GameSupport::IsSupported({ 1, 7, 104, 1 }) && !GameSupport::IsSupported({ 1, 6, 1170, 7 }), "game: the build number has to match too");
		Check(GameSupport::VersionText({ 1, 6, 1179, 0 }) == "1.6.1179" && GameSupport::VersionText({ 1, 5, 97, 0 }) == "1.5.97", "game: version text drops a zero build number");
		Check(GameSupport::UnsupportedNotice({ 1, 6, 1179, 0 }) ==
				"DoorRedirect: game version 1.6.1179 isn't supported (1.6.1170 and 1.7.104 are). Doors work normally.",
			"game: the notification text for an unsupported version");
	}

	// --- 0.7b: the prompt text (dr set-prompt), prompt:<text> in an entry, the per-version site offsets of the coarse search.
	{
		Check(PatchFile::PromptError("Go down to the cellar").empty(), "prompt: plain text is fine");
		Check(PatchFile::PromptError("Exit: Whiterun (100% safe); mind the step").empty(), "prompt: ':', '%', ';' and parentheses are fine");
		Check(PatchFile::PromptError("a|b") == "can't contain '|'" && PatchFile::PromptError("|").find("'|'") != std::string::npos, "prompt: '|' is refused");
		Check(PatchFile::PromptError("two\nlines").find("control") != std::string::npos && PatchFile::PromptError("tab\there").find("control") != std::string::npos &&
				PatchFile::PromptError(std::string("del\x7f")).find("control") != std::string::npos,
			"prompt: control characters are refused");
		Check(PatchFile::PromptError(std::string(PatchFile::kMaxPromptLength, 'x')).empty(), "prompt: the longest allowed text is fine");
		Check(PatchFile::PromptError(std::string(PatchFile::kMaxPromptLength + 1, 'x')).find("too long") != std::string::npos, "prompt: one character more is refused");
		Check(PatchFile::PromptError("").empty(), "prompt: no text is fine (it means automatic; the command handles it)");

		PatchFile::EntryFields fields{ "0x16072~Skyrim.esm", "0x9712~Skyrim.esm", 1.0, 2.0, 3.0, 90.0, 0.0, "navmesh" };
		const std::string      base = "Door = 0x16072~Skyrim.esm|1.00|2.00|3.00|0x9712~Skyrim.esm|90.00|0.00|navmesh";
		Check(PatchFile::FormatEntry(fields) == base, "prompt: no prompt writes nothing");
		fields.prompt = "Go down to the cellar";
		Check(PatchFile::FormatEntry(fields) == base + "|prompt:Go down to the cellar", "prompt: written as the last field, who all not written");
		fields.who = "npcs";
		Check(PatchFile::FormatEntry(fields) == base + "|who:npcs|prompt:Go down to the cellar", "prompt: after who");
		fields.who = "all";
		fields.prompt = "Exit: the Market (who:player) 100%";

		const auto entry = PatchFile::FormatEntry(fields);
		const auto parsed = PatchFile::Parse(entry + "\n", "p_DOOR.ini");
		Check(parsed.errors.empty() && parsed.rules.size() == 1 && parsed.rules[0].prompt && *parsed.rules[0].prompt == fields.prompt &&
				parsed.rules[0].who == Rules::Who::kAll && parsed.rules[0].placement == Rules::Placement::kNavmesh && parsed.rules[0].angleDegrees &&
				*parsed.rules[0].angleDegrees == 90.0f,
			"prompt: an entry with a ':' and a who: inside its text parses back unchanged");

		fields.who = "player";
		fields.prompt = "  Back to the street ";  // the parser trims, as for any field
		const auto both = PatchFile::Parse(PatchFile::FormatEntry(fields) + "\n", "p_DOOR.ini");
		Check(both.errors.empty() && both.rules.size() == 1 && both.rules[0].who == Rules::Who::kPlayer && both.rules[0].prompt && *both.rules[0].prompt == "Back to the street",
			"prompt: who and prompt round-trip together, the text trimmed");
		fields.prompt = "";
		const auto none = PatchFile::Parse(PatchFile::FormatEntry(fields) + "\n", "p_DOOR.ini");
		Check(none.errors.empty() && none.rules.size() == 1 && !none.rules[0].prompt, "prompt: no prompt round-trips as none");

		// Appending the entry to a patch file keeps the whole text on one line.
		const auto appended = PatchFile::Append("", "a note", PatchFile::FormatEntry({ "0x1~A.esm", "0x2~A.esm", 0, 0, 0, 0, 0, "navmesh", "all", "Cellar" }));
		Check(appended.entryLine == 2 && appended.content == "; a note\nDoor = 0x1~A.esm|0.00|0.00|0.00|0x2~A.esm|0.00|0.00|navmesh|prompt:Cellar\n", "prompt: appended as one line");

		// The coarse search's 30933 offsets: identical on both versions up to +0x31C, 7 lower from +0x31D on in 1.6.1170.
		using GameSupport::SearchOffset;
		const GameSupport::Version v17{ 1, 7, 104, 0 }, v16{ 1, 6, 1170, 0 };
		Check(SearchOffset(v17, 0x3CA) == 0x3CA && SearchOffset(v17, 0xBB) == 0xBB, "search: 1.7.104 keeps every offset");
		Check(SearchOffset(v16, 0xBB) == 0xBB && SearchOffset(v16, 0x12C) == 0x12C && SearchOffset(v16, 0x134) == 0x134 && SearchOffset(v16, 0x31C) == 0x31C,
			"search: 1.6.1170 keeps the early offsets");
		Check(SearchOffset(v16, 0x36B) == 0x364 && SearchOffset(v16, 0x373) == 0x36C && SearchOffset(v16, 0x388) == 0x381 && SearchOffset(v16, 0x390) == 0x389 &&
				SearchOffset(v16, 0x3A3) == 0x39C && SearchOffset(v16, 0x3AB) == 0x3A4 && SearchOffset(v16, 0x3C2) == 0x3BB && SearchOffset(v16, 0x3CA) == 0x3C3,
			"search: 1.6.1170's eight late sites are 7 lower");
		Check(SearchOffset(v16, 0x31D) == 0x316, "search: the shift starts at +0x31D");
		Check(!SearchOffset({ 1, 6, 1179, 0 }, 0xBB) && !SearchOffset({ 1, 5, 97, 0 }, 0xBB), "search: an unsupported version has no offsets");
	}

	// --- 0.9: door-facing / door-away: parsing.
	{
		const auto one = [](std::string_view a_text) { return PatchFile::Parse(a_text, "face_DOOR.ini"); };
		const auto word = PatchFile::ParseDoorFacing("door-away");
		Check(word.isDoorFacing && word.value && word.value->away && !word.value->door, "facing: door-away alone");
		const auto facing = PatchFile::ParseDoorFacing("  DOOR-Facing ");
		Check(facing.isDoorFacing && facing.value && !facing.value->away && !facing.value->door, "facing: door-facing, any case, spaces trimmed");
		const auto named = PatchFile::ParseDoorFacing("door-facing:0x16072~Skyrim.esm");
		Check(named.value && !named.value->away && named.value->door && named.value->door->localId == 0x16072 && named.value->door->plugin == "Skyrim.esm", "facing: door-facing:<door token>");
		const auto edid = PatchFile::ParseDoorFacing("door-away: edid:MyDoor~A.esp ");
		Check(edid.value && edid.value->away && edid.value->door && edid.value->door->IsEditorId() && edid.value->door->editorId == "MyDoor", "facing: door-away with an editor ID door and spaces");
		const auto bad = PatchFile::ParseDoorFacing("door-away:bogus");
		Check(bad.isDoorFacing && !bad.value && bad.error.find("door-away") != std::string::npos && bad.error.find("bogus") != std::string::npos, "facing: a bad door token is an error that names it");
		Check(!PatchFile::ParseDoorFacing("door-awayX").isDoorFacing && !PatchFile::ParseDoorFacing("door").isDoorFacing && !PatchFile::ParseDoorFacing("90").isDoorFacing &&
				  !PatchFile::ParseDoorFacing("NE").isDoorFacing && !PatchFile::ParseDoorFacing("").isDoorFacing,
			"facing: other angle values are not door-facing");
		const auto empty = PatchFile::ParseDoorFacing("door-away:");
		Check(empty.isDoorFacing && !empty.value, "facing: door-away: with nothing after the colon is an error");
		Check(PatchFile::FormatDoorFacing(*word.value) == "door-away" && PatchFile::FormatDoorFacing(*named.value) == "door-facing:0x16072~Skyrim.esm" &&
				  PatchFile::FormatDoorFacing(*edid.value) == "door-away:edid:MyDoor~A.esp",
			"facing: FormatDoorFacing writes what ParseDoorFacing reads");

		// In a Door entry, the angle slot (field 6), also when it carries a :token (which looks like a named field).
		auto r = one("Door = 0x1~A.esm|1|2|3|0x2~A.esm|door-away\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && r.rules[0].doorFacing->away && !r.rules[0].doorFacing->door && !r.rules[0].angleDegrees && !r.rules[0].compassDegrees,
			"facing: Door with door-away as the angle");
		r = one("Door = 0x1~A.esm|1|2|3|0x2~A.esm|door-facing:0x16072~Skyrim.esm|-5|safe|who:player|prompt:In\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && !r.rules[0].doorFacing->away && r.rules[0].doorFacing->door && r.rules[0].doorFacing->door->localId == 0x16072 &&
				  r.rules[0].tiltDegrees == -5.0f && r.rules[0].placement == Rules::Placement::kSafe && r.rules[0].who == Rules::Who::kPlayer && r.rules[0].prompt && *r.rules[0].prompt == "In",
			"facing: Door with a named door, tilt, placement and named fields after it");
		r = one("Door-Conditional = IS:A.esp|0x1~A.esm|1|2|3|0x2~A.esm|door-away:0x9~B.esm\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && r.rules[0].doorFacing->door && r.rules[0].doorFacing->door->plugin == "B.esm", "facing: Door-Conditional with a named door");
		r = one("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|door-away\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && r.rules[0].doorFacing->away && r.rules[0].navmesh, "facing: Door-Navmesh with door-away");
		r = one("Door-Navmesh = 0x16072~Skyrim.esm|0x7A2B1~Skyrim.esm|12|winner:A.esp|door-facing:0x5~A.esm|0|exact|who:npcs\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && r.rules[0].doorFacing->door && r.rules[0].placement == Rules::Placement::kExact && r.rules[0].who == Rules::Who::kNpcs,
			"facing: Door-Navmesh with a named door, tilt, placement and who");
		r = one("Door = 0x1~A.esm|1|2|3|0x2~A.esm|door-away:nonsense\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("door-away") != std::string::npos && r.errors[0].find("nonsense") != std::string::npos, "facing: a bad door token in an entry is reported as one");
		r = one("Door = 0x1~A.esm|1|2|3|0x2~A.esm|nope\n");
		Check(r.rules.empty() && r.errors.size() == 1 && r.errors[0].find("door-facing or door-away") != std::string::npos, "facing: the angle error lists the new values");
		r = one("Door = 0x1~A.esm|1|2|3|0x2~A.esm|90|0|navmesh|door-away:0x9~B.esm\n");
		Check(r.rules.empty() && r.errors.size() == 1, "facing: a door-away anywhere but the angle slot is an error");

		// What `dr set-facing` writes is read back.
		PatchFile::EntryFields fields;
		fields.door = "0x1~A.esm";
		fields.cell = "0x2~A.esm";
		fields.angleText = "door-away:0x16072~Skyrim.esm";
		const auto line = PatchFile::FormatEntry(fields);
		Check(line.find("|door-away:0x16072~Skyrim.esm|0.00|navmesh") != std::string::npos, "facing: FormatEntry writes the angle text");
		r = one(line + "\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].doorFacing && r.rules[0].doorFacing->away && r.rules[0].doorFacing->door && r.rules[0].doorFacing->door->localId == 0x16072, "facing: and it reads back");
		fields.angleText = "NE";
		r = one(PatchFile::FormatEntry(fields) + "\n");
		Check(r.errors.empty() && r.rules.size() == 1 && r.rules[0].compassDegrees && *r.rules[0].compassDegrees == 45.0f && !r.rules[0].doorFacing, "facing: a compass letter is written and read the same way");
	}

	// --- 0.9: door-facing / door-away: the normal and the heading.
	{
		constexpr float pi = Facing::kPi;
		const auto near = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
		const auto deg = [](float r) { return r * 180.0f / Facing::kPi; };
		Check(near(Facing::Normalize(-pi / 2.0f), 1.5f * pi) && near(Facing::Normalize(2.0f * pi), 0.0f) && near(Facing::Normalize(7.0f), 7.0f - 2.0f * pi) && Facing::Normalize(std::numeric_limits<float>::quiet_NaN()) == 0.0f,
			"facing: headings are brought into 0..2 pi");
		const auto n0 = Facing::NormalOf(0.0f), n90 = Facing::NormalOf(pi / 2.0f);
		Check(near(n0.x, 0.0f) && near(n0.y, 1.0f) && near(n90.x, 1.0f) && near(n90.y, 0.0f), "facing: the normal is (sin z, cos z): rotation 0 faces north, 90 degrees east");

		// Door at the origin, rotation 0: its plane runs east-west, its normal is north/south.
		Check(near(deg(Facing::AwayHeading(0, 0, 0.0f, 0, 100)), 0.0f), "facing: rotation 0, arrival north of the door: away = north (0)");
		Check(near(deg(Facing::AwayHeading(0, 0, 0.0f, 0, -100)), 180.0f), "facing: rotation 0, arrival south of the door: away = south (180)");
		Check(near(deg(Facing::FacingHeading(0, 0, 0.0f, 0, 100)), 180.0f) && near(deg(Facing::FacingHeading(0, 0, 0.0f, 0, -100)), 0.0f), "facing: door-facing is the opposite heading");
		// Rotation 90: the plane runs north-south, the normal is east/west.
		Check(near(deg(Facing::AwayHeading(0, 0, pi / 2.0f, 50, 3)), 90.0f) && near(deg(Facing::AwayHeading(0, 0, pi / 2.0f, -50, 3)), 270.0f), "facing: rotation 90: away is east when you arrive east, west when west");
		// Rotation 180 (the model turned round): the same plane, the same answer as rotation 0.
		Check(near(deg(Facing::AwayHeading(0, 0, pi, 0, 100)), 0.0f) && near(deg(Facing::AwayHeading(0, 0, pi, 0, -100)), 180.0f), "facing: rotation 180 gives the same away heading as 0 (the model's orientation doesn't matter)");
		Check(near(deg(Facing::AwayHeading(0, 0, -pi / 2.0f, 50, 0)), 90.0f) && near(deg(Facing::AwayHeading(0, 0, 3.0f * pi / 2.0f, 50, 0)), 90.0f), "facing: negative rotations and rotations over 2 pi work");
		// Rotation 45: the normal is north-east/south-west.
		Check(near(deg(Facing::AwayHeading(0, 0, pi / 4.0f, 30, 40)), 45.0f) && near(deg(Facing::AwayHeading(0, 0, pi / 4.0f, -30, -40)), 225.0f), "facing: rotation 45: away is north-east or south-west");
		// The arrival point need not be on the normal: only its side of the plane counts, and the door's own position is the origin of the test.
		Check(near(deg(Facing::AwayHeading(1000, 2000, 0.0f, 1100, 2001)), 0.0f) && near(deg(Facing::AwayHeading(1000, 2000, 0.0f, 900, 1999)), 180.0f),
			"facing: sideways offset doesn't change the side; the door's position is the origin");
		Check(near(deg(Facing::AwayHeading(-1000, -2000, pi / 2.0f, -1100, -2000)), 270.0f), "facing: a door at negative coordinates");
		// Exactly on the plane (or at the door): the model's own +Y.
		Check(near(deg(Facing::AwayHeading(0, 0, 0.0f, 100, 0)), 0.0f) && near(deg(Facing::AwayHeading(5, 5, pi / 2.0f, 5, 5)), 90.0f), "facing: arrival on the plane takes the model's +Y");
		Check(Facing::Heading(true, 0, 0, 0.0f, 0, 10) == Facing::AwayHeading(0, 0, 0.0f, 0, 10) && Facing::Heading(false, 0, 0, 0.0f, 0, 10) == Facing::FacingHeading(0, 0, 0.0f, 0, 10), "facing: Heading picks away or facing");
		// A typical interior door: rotation 270 degrees, the player arrives 90 units in front of it (west of it).
		Check(near(deg(Facing::AwayHeading(100, 100, 3.0f * pi / 2.0f, 10, 100)), 270.0f) && near(deg(Facing::FacingHeading(100, 100, 3.0f * pi / 2.0f, 10, 100)), 90.0f), "facing: rotation 270, arrival west of the door");

		// The nearest door within 1024 units.
		const std::vector<Facing::DoorSpot> doors{ { 7, 500, 0, 0, 0 }, { 3, -300, 0, 0, 0 }, { 9, 0, 2000, 0, 0 }, { 4, 300, 0, 0, 0 } };
		const auto pick = Facing::Nearest(doors, 0, 0, 0);
		Check(pick && doors[*pick].id == 3, "facing: the nearest door, and a tie goes to the lower form ID (3 and 4 both 300 away)");
		const auto none = Facing::Nearest(doors, 0, -5000, 0);
		Check(!none, "facing: no door within 1024 units");
		Check(!Facing::Nearest({}, 0, 0, 0) && Facing::Nearest(doors, 0, 2500, 0) && !Facing::Nearest(doors, 0, 2500, 0, 100.0f), "facing: empty list; a custom range");
		const std::vector<Facing::DoorSpot> far{ { 1, 1024, 0, 0, 0 }, { 2, 1025, 0, 0, 0 } };
		Check(Facing::Nearest(far, 0, 0, 0) == std::optional<std::size_t>(0), "facing: exactly 1024 units counts, 1025 doesn't");
		const std::vector<Facing::DoorSpot> tall{ { 1, 0, 0, 900, 0 }, { 2, 400, 0, 0, 0 } };
		Check(Facing::Nearest(tall, 0, 0, 0) == std::optional<std::size_t>(1), "facing: distance is in 3D (a door 900 up is farther than one 400 aside)");
	}

	// --- 0.10: risk checks (the game-free parts: findings, comment lines, noise filters, the vanilla table).
	{
		using Risks::Severity;
		Check(Risks::Name(Severity::kHigh) == "high" && Risks::Name(Severity::kMedium) == "medium" && Risks::Name(Severity::kLow) == "low", "risks: severity names");
		Check(Risks::ParseSeverity("HIGH") == Severity::kHigh && Risks::ParseSeverity("medium") == Severity::kMedium && !Risks::ParseSeverity("urgent"), "risks: severities parse without case");
		Check(Risks::kRules.size() == 12 && Risks::RuleRank("alias-forced") == 0 && Risks::RuleRank("location-property") == 11 && Risks::RuleRank("nope") == 12, "risks: twelve rules, ranked in the spec's order");
		Check(Risks::IsDestinationRule("arrival-side") && Risks::IsDestinationRule("dest-watched-location") && Risks::IsDestinationRule("location-property") && Risks::IsDestinationRule("no-way-out") &&
				  !Risks::IsDestinationRule("alias-forced") && !Risks::IsDestinationRule("origin-watched"),
			"risks: which rules depend on the destination");

		// Sorting and counting.
		std::vector<Risks::Finding> found{
			{ Severity::kLow, "state-gated", "locked" },
			{ Severity::kMedium, "trigger-near", "t" },
			{ Severity::kHigh, "door-script", "d" },
			{ Severity::kHigh, "alias-forced", "a" },
			{ Severity::kMedium, "arrival-side", "x" },
			{ Severity::kMedium, "trigger-near", "t2" },
		};
		Risks::Sort(found);
		Check(found[0].rule == "alias-forced" && found[1].rule == "door-script" && found[2].text == "t" && found[3].text == "t2" && found[4].rule == "arrival-side" && found[5].rule == "state-gated",
			"risks: high first, then by severity and rule rank, found order kept within a rule");
		const auto counts = Risks::Count(found);
		Check(counts.high == 2 && counts.medium == 3 && counts.low == 1 && counts.Total() == 6 && counts.Risky() == 5, "risks: counts");
		Check(Risks::WarningText(counts) == "DR: Warning: this door has 5 risk(s) (2 high). Run 'dr door-info' for details. They will be written into the patch as comments.", "risks: the add-door warning");
		Check(Risks::WarningText(Risks::Count(std::vector<Risks::Finding>{ { Severity::kLow, "state-gated", "x" } })).empty() && Risks::WarningText({}).empty(), "risks: no warning without a high or medium risk");

		// Wording.
		Check(Risks::Describe("quest", { "Skyrim.esm", 0x2610C, "MS02" }) == "Skyrim.esm quest 0x0002610C MS02", "risks: a quest as the spec writes it");
		Check(Risks::Describe("trigger", { "", 0, "TGDoorCloserRef" }) == "trigger TGDoorCloserRef" && Risks::Describe("reference", { "A.esp", 0xEAA, "" }) == "A.esp reference 0x00000EAA",
			"risks: parts that aren't known are left out");
		Check(Risks::TriggerText({ "Skyrim.esm", 0x107056, "StartSceneTrig" }, "StartSceneTriggerSpecificTime", "OnTriggerEnter", 412, "the door") ==
				  "Skyrim.esm trigger 0x00107056 StartSceneTrig (StartSceneTriggerSpecificTime: OnTriggerEnter) 412 units from the door",
			"risks: the spec's trigger example");
		Check(Risks::ScriptWithEvents("S", "OnActivate,OnLoad") == "S (OnActivate,OnLoad)" && Risks::ScriptWithEvents("S", "") == "S", "risks: script with events");

		// The comment lines.
		const Risks::Finding alias{ Severity::kHigh, "alias-forced", "Skyrim.esm quest 0x0002610C MS02, alias \"CaravanDoor\" is forced to this door" };
		Check(Risks::CommentLine(alias) == "; DR-RISK high alias-forced: Skyrim.esm quest 0x0002610C MS02, alias \"CaravanDoor\" is forced to this door", "risks: a comment line as the spec writes it");
		Check(Risks::CommentLine({ Severity::kLow, "state-gated", "two\nlines\r\nof text " }) == "; DR-RISK low state-gated: two lines  of text", "risks: a comment is one line");
		const auto parsed = Risks::ParseComment(Risks::CommentLine(alias));
		Check(parsed && parsed->severity == Severity::kHigh && parsed->rule == "alias-forced" && parsed->text == alias.text, "risks: a comment line reads back");
		Check(Risks::ParseComment("  ;DR-RISK   medium   trigger-near:   x ") && Risks::ParseComment("  ;DR-RISK   medium   trigger-near:   x ")->text == "x", "risks: white space around the parts is fine");
		Check(!Risks::ParseComment("; a note") && !Risks::ParseComment(";OFF Door = x") && !Risks::ParseComment("; DR-RISK nonsense") && !Risks::ParseComment("; DR-RISK urgent alias: x") && !Risks::ParseComment("Door = 1|2"),
			"risks: other lines and badly formed ones aren't comments");
		Check(Risks::IsRiskLine("; DR-RISK nonsense") && Risks::IsRiskLine("\t; dr-risk high a: b") && !Risks::IsRiskLine("; DR-RISKY") && !Risks::IsRiskLine("DR-RISK high a: b") && !Risks::IsRiskLine(";OFF ; DR-RISK high a: b"),
			"risks: IsRiskLine accepts our lines (a malformed one too, so a refresh replaces it)");
		const std::vector<std::string> stored{ Risks::CommentLine(alias), "; DR-RISK medium arrival-side: door-script: whatever", "; DR-RISK medium trigger-near: t (x)" + std::string(Risks::kTableLabel) };
		const std::vector<Risks::Finding> same{ alias, { Severity::kMedium, "arrival-side", "changed text" } };
		Check(!Risks::CommentsDiffer(stored, same), "risks: destination rules and table lines don't count as a difference");
		Check(Risks::CommentsDiffer(stored, std::vector<Risks::Finding>{}), "risks: a missing finding is a difference");
		Check(Risks::CommentsDiffer(stored, std::vector<Risks::Finding>{ alias, { Severity::kMedium, "trigger-near", "new trigger" } }), "risks: a new finding is a difference");
		Check(Risks::CommentsDiffer(stored, std::vector<Risks::Finding>{ { Severity::kMedium, "alias-forced", alias.text } }), "risks: a changed severity is a difference");
		Check(!Risks::CommentsDiffer(std::vector<std::string>{}, std::vector<Risks::Finding>{}), "risks: nothing and nothing is the same");

		// The noise filters: one table (RiskTables.inc).
		Check(Risks::GlobMatch("PlayerBookShelf*", "PlayerBookShelfTriggerSCRIPT") && Risks::GlobMatch("*nofollow*", "DefaultNoFollowDoorScript") && Risks::GlobMatch("a*b*c", "aXXbYYc") &&
				  !Risks::GlobMatch("a*b*c", "aXXbYY") && Risks::GlobMatch("*", "") && Risks::GlobMatch("abc", "ABC") && !Risks::GlobMatch("abc", "abcd"),
			"risks: glob matching ('*' only, no case)");
		for (const auto* name : { "DefaultNoFollowDoorScript", "defaultNoEnemiesFollowDoorScript", "SomeNoFollowThing", "defaultBlockActivation", "defaultBlockFollowerActivation" }) {
			Check(Risks::ClassifyScript(name) == Risks::ScriptClass::kBenign, std::string("risks: benign script ") + name);
		}
		for (const auto* name : { "PlayerBookShelfTriggerSCRIPT", "BYOHHouseCraftingTriggerScript", "MusicTriggerScript", "FXCameraShake", "defaultLightToggle" }) {
			Check(Risks::ClassifyScript(name) == Risks::ScriptClass::kNoise, std::string("risks: noise script ") + name);
		}
		Check(Risks::ClassifyScript("CWLockDuringSiegeScript") == Risks::ScriptClass::kLock && Risks::ClassifyScript("defaultunlockonload") == Risks::ScriptClass::kLock &&
				  Risks::ClassifyScript("MQ201EmbassyFrontDoorScript") == Risks::ScriptClass::kNormal && Risks::ClassifyScript("defaultsetStageTrigSCRIPT") == Risks::ScriptClass::kNormal,
			"risks: lock-only and ordinary scripts");
		Check(Risks::ClassifyEvent("onactivate") == Risks::EventClass::kActivation && Risks::ClassifyEvent("OnTriggerEnter") == Risks::EventClass::kOther && Risks::ClassifyEvent("OnUpdate") == Risks::EventClass::kNone,
			"risks: events are classified without case");
		const auto listed = Risks::ListedEvents(std::vector<std::string>{ "OnUpdate", "onLoad", "ONACTIVATE", "Helper", "OnActivate" });
		Check(listed == std::vector<std::string>{ "OnActivate", "OnLoad" }, "risks: the listed events are the table's, once each, in table order");
		const std::vector<std::string> none, activate{ "OnActivate", "OnLoad" }, load{ "OnLoad" };
		Check(Risks::DoorScriptSeverity("MQ201EmbassyFrontDoorScript", activate, true) == Severity::kHigh && Risks::DoorScriptSeverity("X", load, true) == Severity::kMedium &&
				  Risks::DoorScriptSeverity("X", none, true) == Severity::kMedium && Risks::DoorScriptSeverity("X", none, false) == Severity::kMedium,
			"risks: a door script is high with an activation event, else medium");
		Check(!Risks::DoorScriptSeverity("DefaultNoFollowDoorScript", activate, true) && !Risks::DoorScriptSeverity("BYOHHouseDoor", activate, true) && Risks::DoorScriptSeverity("CWLockDuringSiegeScript", load, true) == Severity::kLow,
			"risks: benign and noise door scripts aren't reported; a lock-only one is low");
		Check(Risks::TriggerScriptReported("defaultsetStageTrigSCRIPT") && !Risks::TriggerScriptReported("PlayerBookShelfTriggerSCRIPT") && !Risks::TriggerScriptReported("defaultBlockFollowerActivation"),
			"risks: trigger scripts: set-stage kept, bookshelf and follower blocking dropped");

		// The generated vanilla table.
		Check(Risks::VanillaDoorCount() > 400 && Risks::VanillaItemCount() > Risks::VanillaDoorCount(), "risks: the vanilla table is there");
		const auto winterhold = Risks::VanillaFor("0x3EF59~Skyrim.esm");
		Check(winterhold.size() == 2 && !winterhold[0].arrival && std::string_view(winterhold[0].edid) == "WinterholdInitialSceneTriggerRef" && winterhold[0].distance == 111 && winterhold[1].arrival &&
				  std::string_view(winterhold[1].plugin) == "Skyrim.esm" && winterhold[1].id == 0xEAA && std::string_view(winterhold[1].script) == "WinterholdJailTriggerScript",
			"risks: the Winterhold jail door has its own trigger and the arrival side's");
		Check(Risks::VanillaFor("0x1~Nowhere.esp").empty() && Risks::VanillaFor("").empty() && Risks::VanillaFor("0x3EF59~skyrim.esm").empty(), "risks: unknown doors have no items (the token is exact)");
		const auto own = Risks::FromVanilla(winterhold[0], "the door");
		Check(own && own->severity == Severity::kMedium && own->rule == "trigger-near" &&
				  own->text == "trigger WinterholdInitialSceneTriggerRef (DialogueWinterholdInitialTriggerScript: OnTriggerEnter) 111 units from the door" + std::string(Risks::kTableLabel),
			"risks: a table trigger as a finding, labelled");
		const auto arrival = Risks::FromVanilla(winterhold[1], "the arrival door");
		Check(arrival && arrival->rule == "arrival-side" && arrival->severity == Severity::kMedium && arrival->text.starts_with("trigger-near: Skyrim.esm trigger 0x00000EAA (WinterholdJailTriggerScript: OnTriggerEnter) 36 units from the arrival door"),
			"risks: an arrival-side table item is rule arrival-side, naming the inner rule");
		// Nothing in the table is a benign or noise script, and every item has what its kind needs.
		bool clean = true, shaped = true;
		for (const auto token : { "0x3EF59~Skyrim.esm" }) {
			for (const auto& item : Risks::VanillaFor(token)) {
				clean = clean && Risks::TriggerScriptReported(item.script);
				shaped = shaped && *item.script;
			}
		}
		Check(clean && shaped, "risks: table items are filtered and have scripts");
		Check(Risks::NoWayOut("Cellar").severity == Severity::kHigh && Risks::NoWayOut("Cellar").rule == "no-way-out" && Risks::NoWayOut("Cellar").text.find("Cellar") != std::string::npos, "risks: the no-way-out line");
	}

	// --- 0.10: DR-RISK comment lines in patch files.
	{
		const std::string entry = "Door = 0x16072~Skyrim.esm|0x9712~Skyrim.esm|1|2|3|0|0|navmesh|";
		const std::vector<std::string> risks{ "; DR-RISK high alias-forced: a", "; DR-RISK low state-gated: b" };

		auto appended = PatchFile::Append("", "my note", risks, entry);
		Check(appended.content == "; my note\n; DR-RISK high alias-forced: a\n; DR-RISK low state-gated: b\n" + entry + "\n" && appended.entryLine == 4, "riskfile: note, then the risk lines, then the entry");
		appended = PatchFile::Append("; header\nDoor = x", "", risks, entry);
		Check(appended.content == "; header\nDoor = x\n; DR-RISK high alias-forced: a\n; DR-RISK low state-gated: b\n" + entry + "\n" && appended.entryLine == 5, "riskfile: appended to an old file, entry line counted");
		Check(PatchFile::Append("", "n", std::span<const std::string>{}, entry).content == PatchFile::Append("", "n", entry).content, "riskfile: no risk lines = the old Append");

		// Parsing ignores the lines; listing keeps the note and counts the lines.
		const auto parse = PatchFile::Parse(appended.content, "t_DOOR.ini");
		Check(parse.errors.empty() || parse.rules.size() <= 1, "riskfile: the parser accepts a file with risk comments");
		const std::string file = "; the cellar\n; DR-RISK high alias-forced: a\n; DR-RISK low state-gated: b\n" + entry + "\n\n; DR-RISK low state-gated: c\n" + entry + "\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n";
		const auto entries = PatchFile::ListEntries(file);
		Check(entries.size() == 3 && entries[0].note == "the cellar" && entries[0].riskComments == 2 && entries[0].firstLine == 4 && entries[1].note.empty() && entries[1].riskComments == 1 && entries[2].riskComments == 0,
			"riskfile: ListEntries keeps the note above the risk lines and counts them");
		Check(PatchFile::EntryLine(entries[0]).find("(2 risk comments)  ; the cellar") != std::string::npos && PatchFile::EntryLine(entries[1]).find("(1 risk comment)") != std::string::npos &&
				  PatchFile::EntryLine(entries[2]).find("risk comment") == std::string::npos,
			"riskfile: list-entries shows the count");
		const auto block = PatchFile::RiskBlockAbove(file, 4);
		Check(block.count == 2 && block.first == 2 && block.lines[0] == "; DR-RISK high alias-forced: a" && PatchFile::RiskBlockAbove(file, 2).count == 0 && PatchFile::RiskBlockAbove(file, 1).count == 0 &&
				  PatchFile::RiskBlockAbove(file, 99).count == 0 && PatchFile::RiskBlockAbove(file, entries[2].firstLine).count == 0,
			"riskfile: the block above an entry");

		// Replacing: new lines, none, an entry without a block, several entries at once.
		const auto replaced = PatchFile::SetRiskComments(file, { { entries[0].firstLine, { "; DR-RISK medium trigger-near: new" } } });
		Check(replaced == "; the cellar\n; DR-RISK medium trigger-near: new\n" + entry + "\n\n; DR-RISK low state-gated: c\n" + entry + "\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n",
			"riskfile: a block is replaced, everything else stays");
		const auto removed = PatchFile::SetRiskComments(file, { { entries[0].firstLine, {} }, { entries[1].firstLine, {} } });
		Check(removed == "; the cellar\n" + entry + "\n\n" + entry + "\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n", "riskfile: blocks are removed");
		const auto inserted = PatchFile::SetRiskComments(file, { { entries[2].firstLine, { "; DR-RISK low state-gated: z" } }, { entries[0].firstLine, { "; DR-RISK high door-script: y", "; DR-RISK low state-gated: x" } } });
		Check(inserted == "; the cellar\n; DR-RISK high door-script: y\n; DR-RISK low state-gated: x\n" + entry + "\n\n; DR-RISK low state-gated: c\n" + entry + "\n; DR-RISK low state-gated: z\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n",
			"riskfile: several changes at once, a block inserted where there was none");
		Check(PatchFile::SetRiskComments(file, {}) == file && PatchFile::SetRiskComments(file, { { 99, { "; DR-RISK low a: b" } } }) == file, "riskfile: no change, or a line that doesn't exist, leaves the file as it was");
		Check(PatchFile::ListEntries(replaced)[0].riskComments == 1 && PatchFile::ListEntries(replaced)[0].note == "the cellar", "riskfile: a replaced file lists the same note");

		// Line endings, a BOM, a switched-off entry.
		const std::string crlf = "; note\r\n; DR-RISK low a: b\r\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\r\n";
		Check(PatchFile::SetRiskComments(crlf, { { 3, { "; DR-RISK high c: d", "; DR-RISK low e: f" } } }) == "; note\r\n; DR-RISK high c: d\r\n; DR-RISK low e: f\r\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\r\n",
			"riskfile: CRLF files keep CRLF");
		const std::string bom = "\xEF\xBB\xBF" "Door = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n";
		Check(PatchFile::SetRiskComments(bom, { { 1, { "; DR-RISK low a: b" } } }) == "\xEF\xBB\xBF" "; DR-RISK low a: b\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n", "riskfile: a BOM stays first");
		const std::string offFile = "; DR-RISK low a: b\n;OFF Door = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n";
		const auto offEntries = PatchFile::ListEntries(offFile);
		Check(offEntries.size() == 1 && !offEntries[0].on && offEntries[0].riskComments == 1 && PatchFile::RiskBlockAbove(offFile, 2).count == 1, "riskfile: a switched-off entry keeps its comments");
		const auto toggled = PatchFile::SetEntry(offFile, 1, true);
		Check(toggled.ok && toggled.content == "; DR-RISK low a: b\nDoor = 0x1~A.esp|0x2~A.esp|1|2|3|0|0|navmesh|\n", "riskfile: toggling an entry leaves its risk comments alone");

		// dr check: the summary and the out-of-date note.
		Checks::Input input;
		Checks::Entry e;
		e.file = "cellar_DOOR.ini"; e.line = 4; e.doorToken = "0x16072~Skyrim.esm";
		e.risk = Checks::RiskSummary{ 2, 1, 0, false, true };
		Checks::Entry quiet;
		quiet.file = "cellar_DOOR.ini"; quiet.line = 9; quiet.doorToken = "0x16073~Skyrim.esm";
		quiet.risk = Checks::RiskSummary{ 0, 0, 3, false, false };
		Checks::Entry fromFile;
		fromFile.file = "cellar_DOOR.ini"; fromFile.line = 12; fromFile.doorToken = "0x16074~Skyrim.esm";
		fromFile.risk = Checks::RiskSummary{ 1, 0, 0, true, false };
		input.entries = { e, quiet, fromFile };
		const auto checked = Checks::Run(input);
		Check(checked.problems == 0 && checked.lines.size() == 3 &&
				  checked.lines[0].text == "DR: cellar_DOOR.ini line 4: door 0x16072~Skyrim.esm: 2 high / 1 medium risk(s) (see the comments above the entry, or 'dr door-info 0x16072~Skyrim.esm')" &&
				  checked.lines[1].text == "DR: cellar_DOOR.ini line 4: door 0x16072~Skyrim.esm: risk comments are out of date: run 'dr refresh-risks cellar'" && checked.lines[2].text.find("counted from the comments") != std::string::npos,
			"riskcheck: summary line, out-of-date note (patch name without _DOOR.ini), counted-from-comments marker; lows and quiet doors say nothing");
	}

	// --- 0.9: Door-Navmesh triangles from a plugin file (skqe reads a hand-built plugin held in memory).
	{
		// A minimal plugin: TES4 (HEDR, one master) and top-level NAVM records. The bytes are built here; reading them is skqe's.
		const auto u16 = [](std::vector<std::uint8_t>& o, std::uint32_t v) { o.push_back(static_cast<std::uint8_t>(v)); o.push_back(static_cast<std::uint8_t>(v >> 8)); };
		const auto u32 = [&](std::vector<std::uint8_t>& o, std::uint32_t v) { u16(o, v & 0xFFFF); u16(o, v >> 16); };
		const auto f32 = [&](std::vector<std::uint8_t>& o, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); u32(o, v); };
		const auto text = [](std::vector<std::uint8_t>& o, std::string_view s) { o.insert(o.end(), s.begin(), s.end()); };
		const auto sub = [&](std::vector<std::uint8_t>& o, std::string_view sig, const std::vector<std::uint8_t>& data) { text(o, sig); u16(o, static_cast<std::uint32_t>(data.size())); o.insert(o.end(), data.begin(), data.end()); };
		const auto record = [&](std::vector<std::uint8_t>& o, std::string_view type, std::uint32_t flags, std::uint32_t id, const std::vector<std::uint8_t>& body) {
			text(o, type); u32(o, static_cast<std::uint32_t>(body.size())); u32(o, flags); u32(o, id); u32(o, 0); u16(o, 44); u16(o, 0); o.insert(o.end(), body.begin(), body.end());
		};
		struct Tri { std::uint32_t v0, v1, v2, flags; };
		const auto nvnm = [&](const std::vector<std::array<float, 3>>& vertices, const std::vector<Tri>& triangles) {
			std::vector<std::uint8_t> d;
			u32(d, 12); u32(d, 0); u32(d, 0); u32(d, 0x0001A2B3);  // version, crc, world 0, parent cell
			u32(d, static_cast<std::uint32_t>(vertices.size()));
			for (const auto& v : vertices) { f32(d, v[0]); f32(d, v[1]); f32(d, v[2]); }
			u32(d, static_cast<std::uint32_t>(triangles.size()));
			for (const auto& t : triangles) { u16(d, t.v0); u16(d, t.v1); u16(d, t.v2); u16(d, 0xFFFF); u16(d, 0xFFFF); u16(d, 0xFFFF); u32(d, t.flags); }
			u32(d, 0); u32(d, 0); u32(d, 0);  // edge links, door links, cover triangles
			u32(d, 4); f32(d, 1000.0f); f32(d, 1000.0f);  // divisor, grid size
			for (int i = 0; i < 6; ++i) f32(d, static_cast<float>(i));  // bounds
			std::vector<std::uint8_t> out;
			sub(out, "NVNM", d);
			return out;
		};
		std::vector<std::uint8_t> file;
		{
			std::vector<std::uint8_t> header, hedr, mast, data;
			f32(hedr, 1.7f); u32(hedr, 3); u32(hedr, 0x801);
			sub(header, "HEDR", hedr);
			text(mast, "Skyrim.esm"); mast.push_back(0);
			sub(header, "MAST", mast);
			u32(data, 0); u32(data, 0);
			sub(header, "DATA", data);
			record(file, "TES4", 0, 0, header);
		}
		const std::vector<std::array<float, 3>> vertices{ { 0, 0, 0 }, { 30, 0, 0 }, { 0, 60, 90 }, { 100, 100, 100 } };
		// 0x01000800: the plugin's own navmesh (master Skyrim.esm is index 0, itself is index 1); 0x0009CB6A: an override of Skyrim.esm's.
		record(file, "NAVM", 0, 0x01000800, nvnm(vertices, { { 0, 1, 2, 0 }, { 1, 2, 3, 0 }, { 0, 1, 3, 0x08 }, { 0, 1, 9, 0 } }));
		record(file, "NAVM", 0, 0x0009CB6A, nvnm(vertices, { { 0, 1, 2, 0 } }));
		record(file, "NAVM", 0x20, 0x0009CB6B, nvnm(vertices, { { 0, 1, 2, 0 } }));  // deleted
		const std::string name = "T.esp";
		const auto read = [&](std::string_view owner, std::uint32_t local, std::uint32_t triangle) {
			return NavmeshFile::ReadMemory(file.data(), file.size(), name, { { std::string(owner), local, triangle } });
		};
		auto rep = read("T.esp", 0x800, 0);
		Check(rep.error.empty() && rep.results.size() == 1 && rep.results[0].status == NavmeshFile::Status::kOk && std::abs(rep.results[0].centroid[0] - 10.0f) < 1e-4f &&
				  std::abs(rep.results[0].centroid[1] - 20.0f) < 1e-4f && std::abs(rep.results[0].centroid[2] - 30.0f) < 1e-4f && rep.results[0].triangleCount == 4 && rep.results[0].vertexCount == 4,
			"navfile: the centroid of triangle 0 of the plugin's own navmesh");
		rep = read("T.esp", 0x800, 1);
		Check(rep.results[0].status == NavmeshFile::Status::kOk && std::abs(rep.results[0].centroid[0] - 130.0f / 3.0f) < 1e-3f && std::abs(rep.results[0].centroid[2] - 190.0f / 3.0f) < 1e-3f, "navfile: triangle 1");
		rep = read("Skyrim.esm", 0x9CB6A, 0);
		Check(rep.results[0].status == NavmeshFile::Status::kOk && std::abs(rep.results[0].centroid[1] - 20.0f) < 1e-4f, "navfile: an override of a master's navmesh is found through the master index");
		rep = read("t.ESP", 0x800, 0);
		Check(rep.results[0].status == NavmeshFile::Status::kOk, "navfile: plugin names compare without case");
		rep = read("T.esp", 0x800, 2);
		Check(rep.results[0].status == NavmeshFile::Status::kBadTriangle && rep.results[0].reason.find("deleted") != std::string::npos, "navfile: a deleted triangle is refused");
		rep = read("T.esp", 0x800, 3);
		Check(rep.results[0].status == NavmeshFile::Status::kBadTriangle && rep.results[0].reason.find("vertex") != std::string::npos, "navfile: a triangle with a missing vertex is refused");
		rep = read("T.esp", 0x800, 4);
		Check(rep.results[0].status == NavmeshFile::Status::kBadTriangle && rep.results[0].reason.find("4 triangles") != std::string::npos && rep.results[0].reason.find("T.esp") != std::string::npos,
			"navfile: a triangle past the end is refused, naming the count and the plugin");
		rep = read("T.esp", 0x801, 0);
		Check(rep.results[0].status == NavmeshFile::Status::kNoRecord, "navfile: no record of that form in the plugin");
		rep = read("Skyrim.esm", 0x9CB6B, 0);
		Check(rep.results[0].status == NavmeshFile::Status::kNoRecord && rep.results[0].reason.find("deleted") != std::string::npos, "navfile: a deleted record is refused");
		rep = read("Other.esm", 0x800, 0);
		Check(rep.results[0].status == NavmeshFile::Status::kNoRecord && rep.results[0].reason.find("Other.esm") != std::string::npos, "navfile: an owner the plugin doesn't list as a master (and isn't) has no record");
		{
			const auto several = NavmeshFile::ReadMemory(file.data(), file.size(), name, { { "T.esp", 0x800, 0 }, { "T.esp", 0x800, 99 }, { "Skyrim.esm", 0x9CB6A, 0 } });
			Check(several.results.size() == 3 && several.results[0].status == NavmeshFile::Status::kOk && several.results[1].status == NavmeshFile::Status::kBadTriangle &&
					  several.results[2].status == NavmeshFile::Status::kOk,
				"navfile: several requests, one open, answered in order");
		}
		const std::uint8_t junk[40] = { 'n', 'o', 't', 'a', 'p', 'l', 'u', 'g', 'i', 'n' };
		const auto broken = NavmeshFile::ReadMemory(junk, sizeof(junk), "J.esp", { { "J.esp", 1, 0 } });
		Check(!broken.error.empty() && broken.results.size() == 1 && broken.results[0].status == NavmeshFile::Status::kReadFailed, "navfile: a file that isn't a plugin is a failed read, not an invalid entry");
		const auto missing = NavmeshFile::Read("C:/definitely/not/here/Nothing.esp", { { "Nothing.esp", 1, 0 } });
		Check(!missing.error.empty() && missing.results[0].status == NavmeshFile::Status::kReadFailed, "navfile: a missing file is a failed read");

		// The part without a file.
		const std::vector<std::array<float, 3>> v{ { 0, 0, 0 }, { 3, 0, 0 }, { 0, 3, 3 } };
		const std::vector<std::array<std::uint32_t, 4>> t{ { 0, 1, 2, 0 }, { 0, 1, 7, 0 }, { 0, 1, 2, NavmeshFile::kTriangleDeleted } };
		const auto c = NavmeshFile::CentroidOf(v, t, 0);
		Check(c.status == NavmeshFile::Status::kOk && c.centroid[0] == 1.0f && c.centroid[1] == 1.0f && c.centroid[2] == 1.0f, "navfile: CentroidOf the unit-ish triangle");
		Check(NavmeshFile::CentroidOf(v, t, 1).status == NavmeshFile::Status::kBadTriangle && NavmeshFile::CentroidOf(v, t, 2).status == NavmeshFile::Status::kBadTriangle &&
				  NavmeshFile::CentroidOf(v, t, 3).status == NavmeshFile::Status::kBadTriangle,
			"navfile: CentroidOf refuses a bad vertex, a deleted triangle and a missing one");
	}


	// --- 0.11: the plugin scanner (type filter, form keys, merged door checks, a hand-built plugin scanned from disk, report text).
	{
		const auto u16 = [](std::vector<std::uint8_t>& o, std::uint32_t v) { o.push_back(static_cast<std::uint8_t>(v)); o.push_back(static_cast<std::uint8_t>(v >> 8)); };
		const auto u32 = [&](std::vector<std::uint8_t>& o, std::uint32_t v) { u16(o, v & 0xFFFF); u16(o, v >> 16); };
		const auto f32 = [&](std::vector<std::uint8_t>& o, float f) { std::uint32_t v; std::memcpy(&v, &f, 4); u32(o, v); };
		const auto text = [](std::vector<std::uint8_t>& o, std::string_view s) { o.insert(o.end(), s.begin(), s.end()); };
		const auto sub = [&](std::vector<std::uint8_t>& o, std::string_view sig, const std::vector<std::uint8_t>& data) { text(o, sig); u16(o, static_cast<std::uint32_t>(data.size())); o.insert(o.end(), data.begin(), data.end()); };
		const auto record = [&](std::vector<std::uint8_t>& o, std::string_view type, std::uint32_t flags, std::uint32_t id, const std::vector<std::uint8_t>& body) {
			text(o, type); u32(o, static_cast<std::uint32_t>(body.size())); u32(o, flags); u32(o, id); u32(o, 0); u16(o, 44); u16(o, 0); o.insert(o.end(), body.begin(), body.end());
		};
		const auto group = [&](std::vector<std::uint8_t>& o, std::string_view label4, std::uint32_t labelValue, std::uint32_t type, const std::vector<std::uint8_t>& body) {
			text(o, "GRUP"); u32(o, static_cast<std::uint32_t>(24 + body.size()));
			if (!label4.empty()) { text(o, label4); } else { u32(o, labelValue); }
			u32(o, type); u32(o, 0); u32(o, 0); o.insert(o.end(), body.begin(), body.end());
		};
		const auto formSub = [&](std::string_view sig, std::uint32_t id) { std::vector<std::uint8_t> o, d; u32(d, id); sub(o, sig, d); return o; };
		const auto cat = [](std::vector<std::uint8_t> a, const std::vector<std::uint8_t>& b) { a.insert(a.end(), b.begin(), b.end()); return a; };
		const auto pos3 = [&](float x, float y, float z) { std::vector<std::uint8_t> d; f32(d, x); f32(d, y); f32(d, z); f32(d, 0); f32(d, 0); f32(d, 0); std::vector<std::uint8_t> o; sub(o, "DATA", d); return o; };
		const auto xtel = [&](std::uint32_t door) { std::vector<std::uint8_t> d, o; u32(d, door); for (int i = 0; i < 6; ++i) f32(d, 0); u32(d, 0); sub(o, "XTEL", d); return o; };
		const auto edid = [&](std::string_view s) { std::vector<std::uint8_t> d, o; text(d, s); d.push_back(0); sub(o, "EDID", d); return o; };

		std::vector<std::uint8_t> file;
		{
			std::vector<std::uint8_t> header, hedr, mast, data;
			f32(hedr, 1.7f); u32(hedr, 3); u32(hedr, 0x801);
			sub(header, "HEDR", hedr);
			text(mast, "Skyrim.esm"); mast.push_back(0);
			sub(header, "MAST", mast);
			u32(data, 0); u32(data, 0);
			sub(header, "DATA", data);
			record(file, "TES4", 0, 0, header);
		}
		// CELL group: the plugin's own interior cell 0x01000900 and, in a cell-children group, an override of Skyrim.esm's door 0x16072 (disabled,
		// moved, another base, no XTEL) in cell 0x1605E, plus its own load door 0x01000801 with a scripted trigger 0x01000802 next to it.
		std::vector<std::uint8_t> cellBody, own, vanilla;
		{
			std::vector<std::uint8_t> d, o;
			u16(d, 1); sub(o, "DATA", d);
			record(cellBody, "CELL", 0, 0x01000900, cat(edid("TestRoom"), o));
		}
		{
			std::vector<std::uint8_t> nameSub = formSub("NAME", 0x00000A1C), prim, vmad, vm;
			record(vanilla, "REFR", 0x800, 0x00016072, cat(nameSub, pos3(500, 0, 0)));
			std::vector<std::uint8_t> door = cat(cat(formSub("NAME", 0x00000A1B), pos3(10, 10, 0)), xtel(0x0001A6F4));
			record(own, "REFR", 0, 0x01000801, door);
			std::vector<std::uint8_t> d;
			for (int i = 0; i < 8; ++i) f32(d, 1.0f);
			sub(prim, "XPRM", d);
			u16(vm, 5); u16(vm, 2); u16(vm, 1); u16(vm, 9); text(vm, "TrigTest1"); vm.push_back(0); u16(vm, 0);
			sub(vmad, "VMAD", vm);
			record(own, "REFR", 0, 0x01000802, cat(cat(cat(formSub("NAME", 0x00000A1D), pos3(100, 10, 0)), prim), vmad));
		}
		std::vector<std::uint8_t> cellGroupBody = cellBody;
		group(cellGroupBody, "", 0x0001605E, 6, vanilla);
		group(cellGroupBody, "", 0x01000900, 6, own);
		group(file, "CELL", 0, 0, cellGroupBody);
		// QUST group: alias 1 "Door" is forced to the plugin's own door.
		{
			std::vector<std::uint8_t> q, alst, alid, ed;
			u32(alst, 1); sub(q, "ALST", alst);
			text(alid, "Door"); alid.push_back(0); sub(q, "ALID", alid);
			q = cat(edid("TestQuest"), q);
			q = cat(q, formSub("ALFR", 0x01000801));
			sub(q, "ALED", {});
			std::vector<std::uint8_t> body;
			record(body, "QUST", 0, 0x01000850, q);
			group(file, "QUST", 0, 0, body);
		}

		// The type filter reads the top-level group labels.
		const auto labels = PluginScan::TopLevelGroups(file.data(), file.size());
		Check(labels.size() == 2 && labels[0] == "CELL" && labels[1] == "QUST", "scan: the top-level group labels of a hand-built plugin");
		Check(PluginScan::Relevant(labels).size() == 2, "scan: CELL and QUST are relevant");
		const std::vector<std::string> irrelevant{ "NPC_", "DIAL", "ARMO", "CELL", "CELL", "NAVI" };
		const auto kept = PluginScan::Relevant(irrelevant);
		Check(kept.size() == 2 && kept[0] == "CELL" && kept[1] == "NAVI", "scan: NPC_, DIAL and ARMO are not relevant; a type is listed once");
		Check(PluginScan::Relevant(std::vector<std::string>{ "DIAL", "NPC_", "WEAP", "INFO" }).empty(), "scan: a plugin of only dialogue, NPCs and items has nothing relevant");
		for (const std::string_view type : { "CELL", "WRLD", "QUST", "SCEN", "PACK", "SMQN", "SMBN", "SMEN", "FACT", "DOOR", "ACTI", "LCTN", "NAVI" }) {
			Check(!PluginScan::Relevant(std::vector<std::string>{ std::string(type) }).empty(), std::format("scan: {} is a relevant type", type));
		}
		Check(PluginScan::TopLevelGroups(file.data(), 20).empty() && PluginScan::TopLevelGroups(reinterpret_cast<const std::uint8_t*>("notaplugin_notaplugin_notaplugin"), 32).empty(), "scan: no groups in a truncated or foreign file");
		std::string groupError;
		Check(PluginScan::TopLevelGroups(std::filesystem::path("C:/definitely/not/here/Nothing.esp"), &groupError).empty() && !groupError.empty(), "scan: a missing file gives no groups and an error");

		// Form keys.
		PluginScan::KeyMaker keys;
		keys.light.insert("light.esp");
		Check(keys.FromSkqe("Skyrim.esm:016072") == "skyrim.esm:16072", "keys: skqe's Owner:ID, lower-case owner, no padding");
		Check(PluginScan::KeyMaker::FromToken("0x16072~Skyrim.esm") == "skyrim.esm:16072", "keys: a runtime token gives the same key as skqe's text");
		Check(keys.FromSkqe("Light.esp:123801") == "light.esp:801" && keys.FromSkqe("cc.esl:000801") == "cc.esl:801", "keys: ESL IDs keep their low 12 bits, by flag or by extension");
		Check(!keys.FromSkqe("None") && !keys.FromSkqe("12:34") && !keys.FromSkqe("Skyrim.esm:12345678901") && !keys.FromSkqe("notaplugin:0001"), "keys: things that are not form keys are refused");
		Check(!PluginScan::KeyMaker::FromToken("edid:Foo~Skyrim.esm") && !PluginScan::KeyMaker::FromToken("0x1~") && !PluginScan::KeyMaker::FromToken("16072~Skyrim.esm"), "keys: other tokens are refused");
		const auto split = PluginScan::SplitKey("skyrim.esm:16072");
		Check(split && split->first == "skyrim.esm" && split->second == 0x16072, "keys: SplitKey");

// The 0.7 checks with a plugin's door changes: deleting the only other way into an interior orphans it.
		{
			PluginScan::Context ctx;
			const auto add = [&](std::uint32_t id, std::uint32_t cell, bool interior, std::uint32_t linked, std::uint32_t dest, bool destInterior) {
				Checks::DoorRec r; r.id = id; r.cell = cell; r.cellInterior = interior; r.linked = linked; r.dest = dest; r.destInterior = destInterior; r.mutual = true;
				ctx.map.doors[id] = r;
			};
			add(1, 10, false, 2, 20, true);   // A: outside, leads into 20
			add(2, 20, true, 1, 10, false);   // B: inside 20, leads out
			add(3, 30, false, 4, 20, true);   // C: elsewhere, leads into 20
			add(4, 20, true, 3, 30, false);   // D: inside 20, leads out to 30
			ctx.map.Index();
			ctx.idOfKey = { { "a.esp:1", 1 }, { "a.esp:2", 2 }, { "a.esp:3", 3 }, { "a.esp:4", 4 }, { "a.esp:c10", 10 }, { "a.esp:c20", 20 }, { "a.esp:c30", 30 } };
			ctx.cellOfDoor = { { "a.esp:1", "a.esp:c10" }, { "a.esp:2", "a.esp:c20" }, { "a.esp:3", "a.esp:c30" }, { "a.esp:4", "a.esp:c20" } };
			Checks::Entry e;
			e.file = "x_DOOR.ini"; e.line = 3; e.doorToken = "0x1~A.esp"; e.doorId = 1; e.destInterior = 50; e.destName = "Elsewhere"; e.destDoors = 1;
			ctx.check.entries.push_back(e);
			ctx.check.redirects[1] = { 1, Rules::Who::kAll, 50 };
			Checks::Input input = ctx.check;
			input.map = &ctx.map;
			Check(Checks::Run(input).problems == 0, "scanmerge: with C leading into the interior too, the entry on A orphans nothing");
			const auto none = PluginScan::NewCheckLines(ctx, {});
			Check(none.empty(), "scanmerge: no edits, no new lines");
			const auto lines = PluginScan::NewCheckLines(ctx, { { "a.esp:3", true, {}, false, {} } });
			Check(lines.size() == 1 && lines[0].starts_with("DR: x_DOOR.ini line 3:") && lines[0].find("last way into") != std::string::npos, "scanmerge: deleting C makes A's entry the last way into the interior: a new problem line");
			const auto disabled = PluginScan::NewCheckLines(ctx, { { "a.esp:3", true, {}, false, {} }, { "a.esp:3", false, "a.esp:c30", false, "a.esp:4" } });
			Check(disabled.empty(), "scanmerge: a door removed and put back leaves the lines as they were");
			const auto added = PluginScan::NewCheckLines(ctx, { { "a.esp:3", true, {}, false, {} }, { "new.esp:800", false, "a.esp:c30", false, "a.esp:4" } });
			Check(added.empty(), "scanmerge: a new door that leads into the interior replaces the way that was deleted");
		}

// A hand-built plugin scanned from disk, against one entry for Skyrim.esm's door 0x16072.
		{
			const auto dir = std::filesystem::temp_directory_path() / "door_redirect_scan_test";
			std::filesystem::create_directories(dir);
			const auto path = dir / "T.esp";
			{
				std::ofstream out(path, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
			}
			PluginScan::Context ctx;
			PluginScan::EntryCtx e;
			e.where = "x_DOOR.ini line 3";
			e.door.known = true; e.door.key = "skyrim.esm:16072"; e.door.label = "0x16072~Skyrim.esm"; e.door.baseKey = "skyrim.esm:A1B"; e.door.cellKey = "skyrim.esm:1605E";
			e.door.pos = { 0, 0, 0 }; e.door.xtelKey = "skyrim.esm:1A6F4";
			e.originKey = "skyrim.esm:1605E"; e.originLabel = "WhiterunBanneredMare";
			ctx.entries.push_back(e);
			const auto result = PluginScan::ScanPlugin(path, false, ctx, nullptr);
			Check(result.status == PluginScan::Status::kScanned && result.groups.size() == 2, "scanfile: the hand-built plugin is scanned (CELL and QUST groups)");
			const auto has = [&](std::string_view rule) {
				return !result.entries.empty() && std::ranges::any_of(result.entries[0].issues, [&](const PluginScan::Issue& i) { return i.rule == rule; });
			};
			Check(has("door-disabled") && has("door-moved") && has("base-changed") && has("xtel-removed"), "scanfile: the entry's door is found disabled, moved, with another base and no teleport data");
			Check(result.entries.size() == 1 && result.entries[0].issues[0].severity == Risks::Severity::kHigh, "scanfile: high issues come first");
			Check(result.doorCount == 1 && result.doors.size() == 1, "scanfile: one load door of its own, with findings");
			const auto hasFinding = [&](std::string_view rule) {
				return !result.doors.empty() && std::ranges::any_of(result.doors[0].findings, [&](const Risks::Finding& f) { return f.rule == rule; });
			};
			Check(hasFinding("alias-forced") && hasFinding("trigger-near"), "scanfile: the door's own quest alias (high) and the scripted trigger next to it (medium) are found");
			Check(!result.doors.empty() && result.doors[0].label == "T.esp door 0x00000801" && result.doors[0].findings.front().severity == Risks::Severity::kHigh && result.doors[0].findings.front().text.find("TestQuest") != std::string::npos,
				"scanfile: a door is named like the DR-RISK comments name forms, and the worst finding is first");
			bool trigger = false;
			if (!result.doors.empty()) {
				for (const auto& f : result.doors[0].findings) {
					trigger = trigger || (f.rule == "trigger-near" && f.text.find("TrigTest1") != std::string::npos && f.text.find("90 units") != std::string::npos);
				}
			}
			Check(trigger, "scanfile: the trigger's script and its distance (90 units) are in the finding");
			const auto report = PluginScan::FormatPlugin(result, false);
			Check(report.find("T.esp (not loaded)") != std::string::npos && report.find("-- 1. Against your patches") != std::string::npos && report.find("-- 2. Load doors") != std::string::npos &&
					  report.find("high alias-forced:") != std::string::npos && report.find("high xtel-removed:") != std::string::npos,
				"scanfile: the report names the plugin, both sections and the findings with severity and rule");
			Check(result.doorsAtLeast(Risks::Severity::kHigh) == 1 && result.patchHigh() == 3 && result.Score() > 0, "scanfile: counts for the summary");
			const auto cancelled = std::atomic<bool>(true);
			const auto stopped = PluginScan::ScanPlugin(path, false, ctx, &cancelled);
			Check(stopped.status == PluginScan::Status::kScanned || stopped.status == PluginScan::Status::kCancelled, "scanfile: a cancel flag is honoured or the plugin was too small to see it");
			// A plugin with nothing relevant is skipped without being opened.
			std::vector<std::uint8_t> boring;
			{
				std::vector<std::uint8_t> header, hedr;
				f32(hedr, 1.7f); u32(hedr, 0); u32(hedr, 0x800);
				sub(header, "HEDR", hedr);
				record(boring, "TES4", 0, 0, header);
				std::vector<std::uint8_t> body;
				group(boring, "NPC_", 0, 0, body);
			}
			const auto boringPath = dir / "Boring.esp";
			{
				std::ofstream out(boringPath, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(boring.data()), static_cast<std::streamsize>(boring.size()));
			}
			const auto skipped = PluginScan::ScanPlugin(boringPath, true, ctx, nullptr);
			Check(skipped.status == PluginScan::Status::kSkipped && skipped.note.find("nothing relevant (no CELL/WRLD/QUST/... records)") == 0, "scanfile: a plugin without relevant records is skipped, with the wording the report uses");
			const auto missing = PluginScan::ScanPlugin(dir / "Missing.esp", true, ctx, nullptr);
			Check(missing.status == PluginScan::Status::kError && !missing.note.empty(), "scanfile: a missing file is an error line, not an exception");

// The summary: worst first, skipped and errors listed.
			const auto summary = PluginScan::FormatSummary({ skipped, result, missing }, 12.0);
			Check(summary.find("T.esp: 4 issue(s) against your patches (3 high); load doors: 1 high, 0 medium (of 1)") != std::string::npos && summary.find("skipped Boring.esp: nothing relevant") != std::string::npos && summary.find("ERROR Missing.esp") != std::string::npos &&
					  summary.find("Scanned 1, skipped 1, errors 1") != std::string::npos,
				"scansummary: per plugin counts, skipped plugins and errors");
PluginScan::JobRequest request;
			request.items.push_back({ path, "T.esp", false, false });
			request.items.push_back({ boringPath, "Boring.esp", false, false });
			request.items.push_back({ dir / "Skyrim.esm", "Skyrim.esm", true, true });
			request.what = "all";
			request.version = "0.11.0";
			request.reportDir = dir / "Reports";
			request.context = std::make_shared<PluginScan::Context>(ctx);
			std::string      doneText;
			std::filesystem::path donePath;
			request.done = [&](const std::string& a_text, const std::filesystem::path& a_path) { doneText = a_text; donePath = a_path; };
PluginScan::RunJob(request, std::atomic<bool>(false));
			std::ifstream  in(donePath, std::ios::binary);
			const std::string written((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			Check(!donePath.empty() && written.starts_with("DoorRedirect 0.11.0 plugin scan") && written.find("==== T.esp (not loaded) ====") != std::string::npos &&
					  doneText.find("skipped Skyrim.esm: base game master") != std::string::npos && donePath.filename().string().starts_with("scan-all-") && donePath.extension() == ".txt",
				"scanjob: one report file with the summary first, a base master skipped, the name scan-all-<time>.txt");
{ std::error_code ec; std::filesystem::remove_all(dir, ec); }
		}
		std::tm when{};
		when.tm_year = 126; when.tm_mon = 11; when.tm_mday = 13; when.tm_hour = 9; when.tm_min = 5; when.tm_sec = 7;
		Check(PluginScan::ReportName("My Mod.esp", when) == "scan-My_Mod.esp-20261213-090507.txt" && PluginScan::ReportName("all", when) == "scan-all-20261213-090507.txt", "scanreport: file names are scan-<plugin or all>-<yyyyMMdd-HHmmss>.txt, spaces made safe");
	}

	std::cout << std::format("{} checks, {} failed\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
