#include "Scanner.h"

#include "Console.h"
#include "Game.h"
#include "PluginScan.h"

#include <thread>

namespace Scanner
{
	namespace
	{
		std::atomic<bool>     g_running{ false };
		std::atomic<bool>     g_cancel{ false };
		std::mutex            g_lock;
		std::filesystem::path g_lastReport;

		std::string Lower(std::string_view a_text)
		{
			std::string out(a_text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		bool IsBaseMaster(std::string_view a_name)
		{
			static constexpr std::array names{ "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm" };
			const auto lower = Lower(a_name);
			return std::ranges::find(names, lower) != names.end();
		}

		std::filesystem::path DataDir()
		{
			return std::filesystem::absolute(std::filesystem::path("Data"));
		}

		std::string Begin(std::vector<PluginScan::JobRequest::Item> a_items, std::string a_what)
		{
			if (g_running.exchange(true)) {
				return "DR: A plugin scan is already running. 'dr cancel-scan' stops it.";
			}
			g_cancel = false;
			PluginScan::JobRequest request;
			request.items = std::move(a_items);
			request.what = std::move(a_what);
			request.version = PLUGIN_VERSION_STRING;
			request.reportDir = std::filesystem::absolute(Game::PatchDir() / "Reports");
			request.context = Game::CaptureScanContext();  // main thread: everything the worker needs from the game
			request.progress = [](const std::string& a_text) {
				SKSE::GetTaskInterface()->AddUITask([a_text] { Console::Print(a_text); });
			};
			request.done = [](const std::string& a_summary, const std::filesystem::path& a_report) {
				{
					const std::scoped_lock lock{ g_lock };
					if (!a_report.empty()) {
						g_lastReport = a_report;
					}
				}
				std::string text = "DR: Plugin scan finished.\n" + a_summary;
				if (!a_report.empty()) {
					text += "Report: " + a_report.string() + "\nRun 'dr open-report' to open it.";
				}
				SKSE::GetTaskInterface()->AddUITask([text] {
					std::string out;
					std::size_t start = 0;
					while (start < text.size()) {
						const auto end = text.find('\n', start);
						const auto line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
						out += (out.empty() ? "" : "\n") + (line.starts_with("DR:") ? line : "DR: " + line);
						if (end == std::string::npos) {
							break;
						}
						start = end + 1;
					}
					Console::Print(out);
				});
			};
			const auto count = request.items.size();
			const auto entries = request.context->entries.size();
			SKSE::log::info("plugin scan: {} plugin(s), {} active entr{} copied from the game; the worker starts", count, entries, entries == 1 ? "y" : "ies");
			std::thread([request = std::move(request)]() mutable {
				try {
					PluginScan::RunJob(request, g_cancel);
				} catch (const std::exception& e) {
					SKSE::log::error("plugin scan failed: {}", e.what());
					if (request.done) {
						request.done(std::string("The scan failed: ") + e.what() + "\n", {});
					}
				}
				g_running = false;
			}).detach();
			return std::format("DR: Scanning {} plugin file(s) on a worker thread against {} active patch entr{}. Progress every few seconds; 'dr cancel-scan' stops it.", count, entries,
				entries == 1 ? "y" : "ies");
		}
	}

	std::vector<PluginFile> ListData()
	{
		std::vector<PluginFile> files;
		auto*                   handler = RE::TESDataHandler::GetSingleton();
		std::error_code         ec;
		for (const auto& entry : std::filesystem::directory_iterator(DataDir(), ec)) {
			if (!entry.is_regular_file(ec)) {
				continue;
			}
			const auto ext = Lower(entry.path().extension().string());
			if (ext != ".esp" && ext != ".esm" && ext != ".esl") {
				continue;
			}
			PluginFile file;
			file.name = entry.path().filename().string();
			if (handler) {
				const auto* loaded = handler->LookupModByName(file.name);
				file.loaded = loaded && loaded->compileIndex != 0xFF;
			}
			files.push_back(std::move(file));
		}
		std::ranges::sort(files, [](const PluginFile& a, const PluginFile& b) { return Lower(a.name) < Lower(b.name); });
		return files;
	}

	std::string StartAll(Which a_which)
	{
		std::vector<PluginScan::JobRequest::Item> items;
		for (const auto& file : ListData()) {
			if ((a_which == Which::kLoaded && !file.loaded) || (a_which == Which::kUnloaded && file.loaded)) {
				continue;
			}
			items.push_back({ DataDir() / file.name, file.name, file.loaded, IsBaseMaster(file.name) });
		}
		if (items.empty()) {
			return "DR: No plugin files to scan in Data.";
		}
		return Begin(std::move(items), "all");
	}

	std::string StartOne(const std::string& a_file)
	{
		for (const auto& file : ListData()) {
			if (Lower(file.name) == Lower(a_file)) {
				std::vector<PluginScan::JobRequest::Item> items;
				items.push_back({ DataDir() / file.name, file.name, file.loaded, false });
				return Begin(std::move(items), file.name);
			}
		}
		return std::format("DR: No plugin file '{}' in Data. Run 'dr list-plugins' to list them.", a_file);
	}

	bool Running()
	{
		return g_running.load();
	}

	std::string Cancel()
	{
		if (!g_running.load()) {
			return "DR: No plugin scan is running.";
		}
		g_cancel = true;
		return "DR: Cancelling the plugin scan; it stops after the plugin it is reading.";
	}

	std::filesystem::path LastReport()
	{
		const std::scoped_lock lock{ g_lock };
		return g_lastReport;
	}
}
