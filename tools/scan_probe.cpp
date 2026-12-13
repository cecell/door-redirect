// Scans plugin files with the same code as `dr scan-plugin` (src/PluginScan.cpp, skqe), without the game, and prints the report and the timings.
//   scan_probe [--data <Data folder>] [--door <Owner.esm>:<hex id> ...] [--quiet] <plugin file> [<plugin file> ...]
// --door: pretends the user has a patch entry for that load door of <Owner.esm> in the Data folder (its base, cell, position and counterpart are read
//         with skqe), so section 1 of the report has something to compare. Without it only section 2 (the plugin's own load doors) is meaningful.
// --quiet: only the timing lines. Reads only; writes nothing.
#include "PluginScan.h"

#include "plugin.h"  // skqe

#include <iostream>

namespace
{
	std::string Lower(std::string s)
	{
		std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	struct RefData
	{
		bool                 ok{ false };
		std::string          key, label, base, cell, xtel;
		std::array<float, 3> pos{};
	};

	// One REFR of a master, read with skqe.
	RefData ReadRef(const skqe::Plugin& a_plugin, const PluginScan::KeyMaker& a_keys, const std::string& a_ownerName, std::uint32_t a_local)
	{
		RefData      out;
		std::uint32_t stored = static_cast<std::uint32_t>(a_plugin.masters().size()) << 24 | a_local;
		const auto*   record = a_plugin.Find(stored);
		if (!record || record->type != "REFR") {
			return out;
		}
		const skqe::Plugin::SigFilter wanted = [](const std::string& s) { return s == "NAME" || s == "DATA" || s == "XTEL"; };
		for (const auto& f : a_plugin.Fields(*record, nullptr, &wanted)) {
			if (f.sig == "NAME" && f.value.IsString()) {
				out.base = a_keys.FromSkqe(f.value.AsString()).value_or("");
			} else if (f.sig == "DATA" && f.value.kind() == skqe::Value::Kind::Map) {
				const auto n = [&](const char* k) { const auto* v = f.value.Find(k); return v ? static_cast<float>(v->kind() == skqe::Value::Kind::Float ? v->AsFloat() : static_cast<double>(v->AsInt())) : 0.0f; };
				out.pos = { n("pos_x"), n("pos_y"), n("pos_z") };
			} else if (f.sig == "XTEL" && f.value.kind() == skqe::Value::Kind::Map) {
				if (const auto* d = f.value.Find("door"); d && d->IsString()) {
					out.xtel = a_keys.FromSkqe(d->AsString()).value_or("");
				}
			}
		}
		out.cell = a_keys.FromSkqe(a_plugin.FormKey(record->parent)).value_or("");
		out.key = a_keys.Make(a_ownerName, a_local);
		out.label = std::format("0x{:X}~{}", a_local, a_ownerName);
		out.ok = true;
		return out;
	}
}

int main(int argc, char** argv)
{
	std::filesystem::path    data = ".";
	std::vector<std::string> doors;
	std::vector<std::filesystem::path> plugins;
	bool quiet = false;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--data" && i + 1 < argc) {
			data = argv[++i];
		} else if (a == "--door" && i + 1 < argc) {
			doors.push_back(argv[++i]);
		} else if (a == "--quiet") {
			quiet = true;
		} else {
			plugins.push_back(a);
		}
	}
	if (plugins.empty()) {
		std::cerr << "usage: scan_probe [--data <Data>] [--door Owner.esm:hex ...] [--quiet] <plugin> ...\n";
		return 2;
	}

	auto context = std::make_shared<PluginScan::Context>();
	// A catalog of our own is not needed: the probe reads the master through the scanner's own catalog by scanning it as a plugin would. For
	// --door the master is opened with the full catalog file when it is next to the exe or given by SKQE_PATTERNS.
	if (!doors.empty()) {
		const char* patterns = std::getenv("SKQE_PATTERNS");
		if (!patterns) {
			std::cerr << "--door needs the environment variable SKQE_PATTERNS = skqe's patterns.json\n";
			return 2;
		}
		std::ifstream in(patterns, std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		skqe::PatternCatalog catalog;
		std::string          error;
		if (!catalog.Load(text, &error)) {
			std::cerr << "patterns: " << error << '\n';
			return 2;
		}
		std::map<std::string, std::unique_ptr<skqe::Plugin>> open;
		for (const auto& d : doors) {
			const auto colon = d.rfind(':');
			const auto owner = d.substr(0, colon);
			const auto local = static_cast<std::uint32_t>(std::stoul(d.substr(colon + 1), nullptr, 16));
			if (!open.contains(owner)) {
				open[owner] = skqe::Plugin::Open((data / owner).wstring(), catalog, &error, "zz");
				if (!open[owner]) {
					std::cerr << owner << ": " << error << '\n';
					return 2;
				}
			}
			const auto& master = *open[owner];
			const auto  me = ReadRef(master, context->keys, owner, local);
			if (!me.ok) {
				std::cerr << d << " is not a REFR of " << owner << '\n';
				return 2;
			}
			PluginScan::EntryCtx e;
			e.where = "probe entry " + d;
			e.door = { true, me.key, me.label, "", me.base, "", me.cell, false, me.pos, me.xtel };
			if (const auto split = PluginScan::SplitKey(me.xtel)) {
				const auto other = ReadRef(master, context->keys, owner, split->second);
				if (other.ok) {
					e.counterpart = { true, other.key, other.label, "", other.base, "", other.cell, false, other.pos, other.xtel };
					e.vanillaKey = other.cell;
					e.vanillaLabel = other.cell;
					context->cellOfDoor[other.key] = other.cell;
					context->interiors.insert(other.cell);
				}
			}
			e.originKey = me.cell;
			e.originLabel = me.cell;
			context->cellOfDoor[me.key] = me.cell;
			context->entries.push_back(std::move(e));
		}
	}

	double total = 0;
	for (const auto& path : plugins) {
		const auto name = path.filename().string();
		const auto r = PluginScan::ScanPlugin(data.empty() || path.is_absolute() || std::filesystem::exists(path) ? path : data / path, true, *context, nullptr);
		total += r.totalMs;
		std::cout << std::format("{}: status {} total {:.1f} ms (open {:.1f}, read {:.1f}), {} records, {} load doors, {} with findings, {} patch issue(s)\n", name, static_cast<int>(r.status), r.totalMs,
			r.openMs, r.indexMs, r.recordCount, r.doorCount, r.doors.size(), r.patchIssues());
		if (r.status != PluginScan::Status::kScanned) {
			std::cout << "  " << r.note << '\n';
		}
		if (!quiet) {
			std::cout << PluginScan::FormatPlugin(r, true);
		}
	}
	std::cout << std::format("total {:.1f} ms\n", total);
	return 0;
}
