#pragma once

// 0.11 plugin scanner, the game side: lists the plugin files of the Data folder and runs PluginScan on a worker thread (SCANNER_SPEC.md). The
// worker gets a copy of the game's data (Game::CaptureScanContext, taken on the calling thread) and posts its console lines back as UI tasks.
namespace Scanner
{
	struct PluginFile
	{
		std::string name;    // file name in Data
		bool        loaded{ false };
	};

	// The .esp / .esm / .esl files directly in Data, sorted by name. Main thread (asks the game which are loaded).
	std::vector<PluginFile> ListData();

	enum class Which
	{
		kAll,
		kLoaded,
		kUnloaded
	};

	// `scan-plugins`: every plugin of the chosen kind (the five base game masters are skipped and listed as such).
	// Returns the console text to print now; the result comes later from the worker. Main thread.
	std::string StartAll(Which a_which);

	// `scan-plugin`: one file name from Data.
	std::string StartOne(const std::string& a_file);

	bool Running();
	// `dr cancel-scan`
	std::string Cancel();
	// The path of the last report written this session (empty = none).
	std::filesystem::path LastReport();
}
