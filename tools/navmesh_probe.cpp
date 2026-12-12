// Reads Door-Navmesh triangles from plugin files the way DoorRedirect.dll does (src/NavmeshFile.cpp, skqe) and prints the timings.
//   navmesh_probe <plugin path> <owner>:<hex form id>:<triangle> [more ...]       one open, every request
//   navmesh_probe --repeat N <plugin path> <request> ...                           N separate opens (each as cold or warm as the OS makes it)
// Reads only; writes nothing.
#include "NavmeshFile.h"

#include <iostream>

int main(int argc, char** argv)
{
	int         repeat = 1;
	int         arg = 1;
	if (argc > 2 && std::string_view(argv[1]) == "--repeat") {
		repeat = std::atoi(argv[2]);
		arg = 3;
	}
	if (argc < arg + 2) {
		std::cerr << "usage: navmesh_probe [--repeat N] <plugin path> <owner>:<hex id>:<triangle> ...\n";
		return 2;
	}
	const std::filesystem::path plugin = argv[arg++];
	std::vector<NavmeshFile::Request> requests;
	for (; arg < argc; ++arg) {
		const std::string text = argv[arg];
		const auto a = text.find(':'), b = text.rfind(':');
		if (a == std::string::npos || a == b) {
			std::cerr << "bad request " << text << '\n';
			return 2;
		}
		NavmeshFile::Request r;
		r.owner = text.substr(0, a);
		r.localId = static_cast<std::uint32_t>(std::stoul(text.substr(a + 1, b - a - 1), nullptr, 16));
		r.triangle = static_cast<std::uint32_t>(std::stoul(text.substr(b + 1)));
		requests.push_back(r);
	}
	for (int i = 0; i < repeat; ++i) {
		const auto report = NavmeshFile::Read(plugin, requests);
		std::cout << std::format("open {:.1f} ms, total {:.1f} ms{}\n", report.openMilliseconds, report.totalMilliseconds, report.error.empty() ? "" : " ERROR " + report.error);
		if (i == 0 || repeat == 1) {
			for (std::size_t k = 0; k < report.results.size(); ++k) {
				const auto& r = report.results[k];
				if (r.status == NavmeshFile::Status::kOk) {
					std::cout << std::format("  {}:{:X}:{} -> ({:.2f}, {:.2f}, {:.2f})  {} vertices, {} triangles, {:.2f} ms\n", requests[k].owner, requests[k].localId, requests[k].triangle,
						r.centroid[0], r.centroid[1], r.centroid[2], r.vertexCount, r.triangleCount, r.milliseconds);
				} else {
					std::cout << std::format("  {}:{:X}:{} -> status {} {}\n", requests[k].owner, requests[k].localId, requests[k].triangle, static_cast<int>(r.status), r.reason);
				}
			}
		}
	}
	return 0;
}
