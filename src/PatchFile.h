#pragma once

#include "Rules.h"

// Patch files: Data\DoorRedirect\<name>_DOOR.ini (format: README.md). Parsing, formatting and file-name rules only
// (no game), so the unit tests can run it.
namespace PatchFile
{
	constexpr std::size_t kMaxConditions = 10;
	constexpr int         kPerPage = 20;
	inline constexpr std::string_view kSuffix = "_DOOR.ini";
	// 0.8: a navmesh's triangle index is 16 bits (0xFFFF is "none" in the engine's edge links), so 65534 is the highest.
	inline constexpr std::uint32_t kMaxTriangle = 65534;

	// Every Door / Door-Conditional / Door-Navmesh entry of a file, in order. A bad entry is reported (file, line, why) and skipped.
	// Rule::index is the entry's line number, Rule::ini is set.
	Rules::ParseResult Parse(std::string_view a_text, std::string_view a_fileName);

	// A compass letter (N NE E SE S SW W NW, any case) -> degrees on the player's compass (N 0, E 90 ...).
	std::optional<float> ParseCompass(std::string_view a_text);

	// 0.9: the angle field's `door-facing` / `door-away` (any case), optionally with the door: `door-facing:0x16072~Skyrim.esm`,
	// `door-away:edid:SomeDoor~Plugin.esp`. isDoorFacing says the text starts with one of the two words (so an error in the door is
	// reported as one, not as "angle must be a number"); value is set when the whole text is valid, else error says why.
	struct DoorFacingParse
	{
		bool                           isDoorFacing{ false };
		std::optional<Rules::DoorFacing> value;
		std::string                    error;
	};
	DoorFacingParse ParseDoorFacing(std::string_view a_text);

	// A form reference as a patch file writes it: "0x16072~Skyrim.esm" or "edid:Name~Plugin.esp".
	std::string RefToken(const Rules::FormRef& a_ref);

	// "door-away" / "door-facing" / "door-away:0x16072~Skyrim.esm": what is written to an entry for a DoorFacing.
	std::string FormatDoorFacing(const Rules::DoorFacing& a_facing);

	// What the game writes for one entry (all 8 positional fields, 2 decimals, then `|who:npcs` / `|who:player` when not all).
	// 0.7: after the positional fields an entry may carry named fields `<key>:<value>` (keys who, prompt; any order, case-insensitive).
	struct EntryFields
	{
		std::string door;   // "0x16072~Skyrim.esm"
		std::string cell;   // interior cell or worldspace: "0x9712~Skyrim.esm"
		double      x{ 0 }, y{ 0 }, z{ 0 };
		double      angle{ 0 };
		double      tilt{ 0 };
		std::string placement{ "navmesh" };
		std::string who{ "all" };  // all, player or npcs; written as a trailing `who:<value>` field only when not "all"
		std::string prompt;        // 0.7b: the door prompt's text; written as a last `prompt:<text>` field only when not empty
		std::string angleText;     // 0.9: written as the angle field instead of `angle` when not empty (a compass letter, door-away, door-facing[:<door>])
	};
	std::string FormatEntry(const EntryFields& a_entry);

	// 0.8: what `dr navm-check` and `dr whereami` print for the navmesh triangle under the player, ready to paste:
	// "navmesh 0x7A2B1~Skyrim.esm triangle 12 (winner: USSEP.esp)", and the same as the fields of a Door-Navmesh entry:
	// "0x7A2B1~Skyrim.esm|12|winner:USSEP.esp".
	std::string NavmeshFragment(std::string_view a_meshToken, std::uint32_t a_triangle, std::string_view a_winner);
	std::string NavmeshFields(std::string_view a_meshToken, std::uint32_t a_triangle, std::string_view a_winner);

	// 0.7b `dr set-prompt <text>`: "" if the text can be written to an entry, else why not (for "DR: The prompt <why>."). The text
	// is as typed (the caller trims it): an entry's fields are separated by '|', and one entry is one line.
	inline constexpr std::size_t kMaxPromptLength = 120;
	std::string PromptError(std::string_view a_text);

	// "0x" + uppercase hex, no padding.
	std::string Hex(std::uint32_t a_value);
	// Two decimals, never "-0.00".
	std::string Fixed2(double a_value);

	// The old file text + "; note" (if any) + the entry line, each ending in a newline (a missing final newline is added).
	struct Appended
	{
		std::string content;
		std::size_t entryLine{ 0 };  // 1-based line number of the entry in content
	};
	Appended Append(std::string_view a_old, std::string_view a_note, std::string_view a_entryLine);
	// 0.10: the same with the entry's `; DR-RISK` comment lines (already formatted, no line ending) between the note and the entry.
	Appended Append(std::string_view a_old, std::string_view a_note, std::span<const std::string> a_riskLines, std::string_view a_entryLine);

	// The patch name from a console argument: a trailing "_DOOR.ini" or "_DOOR" (any case, repeatedly) is stripped; nullopt if not usable as a file name.
	std::optional<std::string> NormalizeName(std::string_view a_argument);

	// How many Door / Door-Conditional entries a patch file's text has (valid or not), for `dr list-patches`.
	std::size_t CountEntries(std::string_view a_text);

	// One line of `dr list-patches`: "<number>. <name>", 8 spaces, "(<N> entries)" ("(1 entry)" for one).
	std::string ListLine(int a_number, std::string_view a_name, std::size_t a_entries);

	// "--12--" -> 12
	std::optional<int> ParseListNumber(std::string_view a_argument);

	// Paging for `dr list-patches`. Pages are 1-based, numbering is continuous (page 2 starts at 21).
	struct ListedPage
	{
		int                      page{ 1 };
		int                      pages{ 1 };
		int                      firstNumber{ 1 };
		std::vector<std::string> names;
	};
	ListedPage MakePage(const std::vector<std::string>& a_all, int a_page, int a_perPage = kPerPage);
	// "" = the current page (page 1 when none yet), "next", "prev" or a number; clamped to 1..pages. nullopt = not a page.
	std::optional<int> ResolvePage(std::string_view a_argument, int a_current, int a_pages);

	// Names (without the suffix) sorted case-insensitively.
	void SortNames(std::vector<std::string>& a_names);
}

// 0.6: entries as the user sees them (numbered), switching them off and on, selectors, the game's calendar text. No game.
namespace PatchFile
{
	// What switching an entry off puts in front of every one of its lines. A line like that is a comment to the parser.
	inline constexpr std::string_view kOffPrefix = ";OFF ";

	// One Door / Door-Conditional / Door-Navmesh entry of a file, as listed by `dr list-entries`. Switched-off entries (every line prefixed
	// with kOffPrefix) are listed too, so the numbers don't change when an entry is toggled.
	struct EntryInfo
	{
		std::size_t number{ 0 };      // 1-based, in file order
		std::size_t firstLine{ 0 };   // 1-based, inclusive
		std::size_t lastLine{ 0 };
		bool        on{ true };
		bool        conditional{ false };  // the key is Door-Conditional
		bool        navmesh{ false };      // 0.8: the key is Door-Navmesh; then `destination` is "navmesh <mesh> triangle <n> (winner: <plugin>)" and x, y, z are empty
		bool        valid{ false };        // the fields could be read (door, x, y, z and destination are there; Door-Navmesh: door, navmesh, triangle and winner)
		std::string door, destination, x, y, z;  // as written
		std::string conditions;                  // "IS:A.esp, NOT:B.esp" (as written), empty if none
		std::string note;                        // the comment line directly above the entry (above its DR-RISK lines, if any), without its ';'
		std::size_t riskComments{ 0 };           // 0.10: the `; DR-RISK` comment lines directly above the entry
	};
	std::vector<EntryInfo> ListEntries(std::string_view a_text);

	// "3. line 12  ON  Door  0x16072~Skyrim.esm -> 0x9712~Skyrim.esm (1.00, 2.00, 3.00)  if IS:A.esp  ; note"
	std::string EntryLine(const EntryInfo& a_entry);

	struct Toggled
	{
		bool        ok{ false };       // false: no such entry
		bool        changed{ false };  // false: it was in that state already; content is the old text
		bool        nowOn{ false };
		std::string content;
	};
	// Entry a_number on (true), off (false) or the other state (nullopt). Off = every line of the entry prefixed with kOffPrefix,
	// on = that prefix removed. Everything else (notes, other entries, line endings, a BOM) is kept as it was.
	Toggled SetEntry(std::string_view a_text, std::size_t a_number, std::optional<bool> a_on);

	// `[<file>] --<n>--`: the file (--<n>-- = line n of the last list-patches, or a name) and the entry number. The entry is the
	// last token; everything before it is the file.
	struct EntryArgs
	{
		bool               hasFile{ false };
		std::optional<int> fileNumber;
		std::string        fileName;  // as typed, when not a number
		std::optional<int> entry;     // nullopt: no --<n>-- at the end
	};
	EntryArgs ParseEntryArgs(std::string_view a_tail);

	// `[<file>] [next|prev|<page>]` for list-entries. A last word that is next, prev or digits is the page.
	struct ListArgs
	{
		bool               hasFile{ false };
		std::optional<int> fileNumber;
		std::string        fileName;
		std::string        page;  // "", "next", "prev" or digits
	};
	ListArgs ParseListArgs(std::string_view a_tail);

	// "14:05, 17 Last Seed, 4E 201" from the calendar's values (month 0 = Morning Star).
	std::string FormatGameTime(float a_hour, float a_day, std::uint32_t a_month, std::uint32_t a_year);
}

// 0.10: the `; DR-RISK <severity> <rule>: <text>` comment lines above an entry (RISK_SPEC.md). The parsers treat them as comments.
namespace PatchFile
{
	// The DR-RISK lines directly above one entry.
	struct RiskBlock
	{
		std::size_t              first{ 0 };  // 1-based line of the block's first line (0 = there are none)
		std::size_t              count{ 0 };
		std::vector<std::string> lines;       // trimmed
	};
	// a_entryLine: the 1-based line of the entry (EntryInfo::firstLine).
	RiskBlock RiskBlockAbove(std::string_view a_text, std::size_t a_entryLine);

	// One entry's new comment lines (empty = remove them): a_firstLine is EntryInfo::firstLine.
	struct RiskChange
	{
		std::size_t              firstLine{ 0 };
		std::vector<std::string> lines;
	};
	// Replaces the DR-RISK lines above each listed entry by its new lines (placed directly above the entry, below any note). Everything
	// else stays as it was: other comments, the entries, line endings (new lines take the entry line's), a BOM.
	std::string SetRiskComments(std::string_view a_text, std::vector<RiskChange> a_changes);
}

namespace PatchFile
{
	// File order: character by character, letters lowercased, '_' below '0'. So: _ 1 11 2 44 5 A (not "natural" number order).
	bool Less(std::string_view a_lhs, std::string_view a_rhs);

	// "0x<hex>~<plugin>" or "edid:<editor id>~<plugin>".
	std::optional<Rules::FormRef> ParseFormRef(std::string_view a_text);

	// How many of the entries a predicate (door resolves to the wanted reference) accepts, plain or conditional.
	std::size_t CountMatching(std::span<const Rules::Rule> a_rules, const std::function<bool(const Rules::Rule&)>& a_match);

	// An existing plain entry for the same door with a destination near a new one.
	constexpr float kNearUnits = 300.0f;
	struct Hit
	{
		std::string patch;
		std::size_t line{ 0 };
		float       distance{ 0.0f };
	};
	float Distance(const std::array<float, 3>& a_lhs, const std::array<float, 3>& a_rhs);
	// The plain (no condition) entries a_match accepts (same door, same cell/worldspace) within kNearUnits of a_position.
	std::vector<Hit> Nearby(std::string_view a_patch, std::span<const Rules::Rule> a_rules, const std::function<bool(const Rules::Rule&)>& a_match,
		const std::array<float, 3>& a_position);
	// Nearest first (ties keep their order).
	void SortNearest(std::vector<Hit>& a_hits);
}
