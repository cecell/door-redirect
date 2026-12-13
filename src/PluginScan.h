#pragma once

#include "Checks.h"
#include "Risks.h"

#include <atomic>
#include <functional>
#include <ctime>
#include <unordered_set>

// 0.11 plugin scanner (SCANNER_SPEC.md): checks a plugin file that is in the Data folder, loaded or not, against the user's patches and rates
// the load doors it adds or changes with the twelve 0.10 rules. Everything here is game-free: the game side (Scanner.cpp, Game.cpp) copies what
// it needs into a Context on the main thread BEFORE the worker starts; the worker reads plugin files with skqe (the user's verified reader,
// linked into the DLL; nothing here parses plugin bytes except the top-level group labels of the type filter) and never touches game data.
namespace PluginScan
{
	// ---- type filter

	// Record types a plugin must have (as top-level groups) to be scanned. DIAL/INFO and NPC_ are left out on purpose.
	inline constexpr std::array kRelevantTypes{ std::string_view("CELL"), std::string_view("WRLD"), std::string_view("QUST"), std::string_view("SCEN"),
		std::string_view("PACK"), std::string_view("SMQN"), std::string_view("SMBN"), std::string_view("SMEN"), std::string_view("FACT"),
		std::string_view("DOOR"), std::string_view("ACTI"), std::string_view("LCTN"), std::string_view("NAVI") };

	// The labels of the top-level GRUPs of a plugin held in memory (the TES4 record is skipped; a group's size covers all it holds, so this
	// reads one header per group). The one place plugin bytes are read by hand (the user's exception for the type filter).
	std::vector<std::string> TopLevelGroups(const std::uint8_t* a_bytes, std::size_t a_size);
	// The same from a file (reads headers only). Empty + a_error set when the file can't be read.
	std::vector<std::string> TopLevelGroups(const std::filesystem::path& a_file, std::string* a_error);
	// The labels that are in kRelevantTypes, in the order given.
	std::vector<std::string> Relevant(std::span<const std::string> a_labels);

	// ---- form keys: "skyrim.esm:16072" (lower-case owner, hex local ID, ESL IDs masked to 12 bits)

	class KeyMaker
	{
	public:
		std::unordered_set<std::string> light;  // lower-case names of light plugins (by flag); a name ending in .esl counts too

		bool                       IsLight(std::string_view a_owner) const;
		std::string                Make(std::string_view a_owner, std::uint32_t a_id) const;
		// skqe's "Owner.esm:012EB7" (nullopt for anything else: numbers, "None", plain text)
		std::optional<std::string> FromSkqe(std::string_view a_text) const;
		// the runtime token "0x16072~Skyrim.esm" (the game masked an ESL ID already)
		static std::optional<std::string> FromToken(std::string_view a_token);
	};
	// "skyrim.esm:16072" -> ("skyrim.esm", 0x16072)
	std::optional<std::pair<std::string, std::uint32_t>> SplitKey(std::string_view a_key);

	// ---- what the game side copies before the worker starts

	struct DoorState
	{
		bool                 known{ false };  // the reference was in memory
		std::string          key;             // canonical
		std::string          label;           // "0x16072~Skyrim.esm"
		std::string          edid;
		std::string          baseKey;
		std::string          baseLabel;
		std::string          cellKey;
		bool                 disabled{ false };
		std::array<float, 3> pos{};
		std::string          xtelKey;  // the vanilla counterpart (its XTEL door)
	};

	struct EntryCtx
	{
		std::string  where;  // "Foo_DOOR.ini line 3" (Checks::Where)
		DoorState    door;
		DoorState    counterpart;
		std::string  originKey, originLabel, originLocKey;      // the cell the door stands in
		std::string  vanillaKey, vanillaLabel, vanillaLocKey;   // X: where the door leads without the entry
		std::string  redirectKey, redirectLabel, redirectLocKey;  // Y: where the entry leads (an interior; empty for an exterior)
		bool         hasNav{ false };
		std::string  navKey, navLabel, navOwner, navWinner;  // Door-Navmesh: the navmesh form, as written, its owner plugin and the winner
		std::uint32_t navLocal{ 0 };
		std::size_t  knownHigh{ 0 }, knownMedium{ 0 };  // the 0.10 risks of the door today
	};

	struct Context
	{
		std::vector<std::string>                         loadOrder;  // lower-case file names, in load order
		KeyMaker                                         keys;
		std::vector<EntryCtx>                            entries;    // active entries
		Checks::DoorMap                                  map;        // the 0.7 door map (runtime IDs)
		Checks::Input                                    check;      // the 0.7 input for the active entries (map pointer is set at use)
		std::unordered_map<std::string, std::uint32_t>   idOfKey;    // door and cell keys -> runtime IDs (doors in the map, cells they stand in)
		std::unordered_map<std::string, std::string>     cellOfDoor; // door key -> its cell key
		std::unordered_set<std::string>                  interiors;  // cell keys known to be interiors
		std::unordered_map<std::uint32_t, std::string>   names;      // runtime ID -> label (cells and doors the check lines mention)
		std::string                                      note;       // what could not be copied (shown in the report)
	};

	// ---- results

	struct Issue
	{
		Risks::Severity severity{ Risks::Severity::kMedium };
		std::string     rule;
		std::string     text;
	};

	struct EntryResult
	{
		std::string        where;
		std::string        title;  // one line naming the door, cells and navmesh
		std::vector<Issue> issues;
	};

	struct DoorRating
	{
		std::string                 label;  // "Foo.esp door 0x00000801 FooDoor"
		std::vector<Risks::Finding> findings;
	};

	enum class Status
	{
		kScanned,
		kSkipped,    // nothing relevant, or a base game master in `scan-plugins`
		kError,
		kCancelled
	};

	struct PluginResult
	{
		std::string              name;
		bool                     loaded{ false };
		Status                   status{ Status::kScanned };
		std::string              note;                  // skipped / error: why
		std::vector<std::string> groups;                // the relevant top-level groups found
		std::size_t              recordCount{ 0 };
		double                   openMs{ 0 }, indexMs{ 0 }, totalMs{ 0 };
		std::vector<EntryResult> entries;               // only entries with issues
		std::size_t              entriesChecked{ 0 };
		std::vector<DoorRating>  doors;                 // load doors with findings
		std::size_t              doorCount{ 0 };        // load doors the plugin adds or changes
		std::vector<std::string> notes;
		std::size_t              patchIssues() const;
		std::size_t              patchHigh() const;
		std::size_t              doorsAtLeast(Risks::Severity a_severity) const;  // doors whose worst finding is a_severity or worse
		// worst-first sort key
		long long                Score() const;
	};

	// Scans one plugin file. a_loaded: it is in the current load order (the comparison is "as loaded"), else "added at the end".
	// a_cancel is polled between records. Never throws.
	PluginResult ScanPlugin(const std::filesystem::path& a_file, bool a_loaded, const Context& a_context, const std::atomic<bool>* a_cancel);

	// ---- report text

	std::string FormatPlugin(const PluginResult& a_result, bool a_loadedMode);
	// The summary table (worst first, then skipped and errors) and the totals line.
	std::string FormatSummary(std::vector<PluginResult> a_results, double a_totalMs);
	// "scan-<what>-<yyyyMMdd-HHmmss>.txt" (anything but letters, digits, - _ . in a_what becomes _)
	std::string ReportName(std::string_view a_what, const std::tm& a_time);

	// ---- the 0.7 checks with a plugin's door changes merged into the door map
	struct DoorEdit
	{
		std::string key;           // the load door (canonical key)
		bool        removed{ false };  // deleted, initially disabled, or no longer a load door
		std::string cell;          // the cell it stands in (canonical key)
		bool        cellInterior{ false };
		std::string linked;        // its XTEL door
	};
	// The lines Checks::Run reports with the edits applied that it doesn't report without them.
	std::vector<std::string> NewCheckLines(const Context& a_context, const std::vector<DoorEdit>& a_edits);

	// ---- job

	struct JobRequest
	{
		struct Item
		{
			std::filesystem::path path;
			std::string           name;
			bool                  loaded{ false };
			bool                  skip{ false };   // base game master in `scan-plugins`
		};
		std::vector<Item>            items;
		std::string                  what;        // report name part: the plugin, or "all"
		std::string                  version;     // the plugin's version, for the report header
		std::filesystem::path        reportDir;
		std::shared_ptr<const Context> context;
		// Called from the worker; the game side posts them to the main thread.
		std::function<void(const std::string&)> progress;
		std::function<void(const std::string& a_summary, const std::filesystem::path& a_report)> done;
	};

	// Runs the whole job on the calling thread (the game side calls this from its worker thread).
	void RunJob(const JobRequest& a_request, const std::atomic<bool>& a_cancel);
}
