#pragma once

// 0.9: reads Door-Navmesh triangles from the plugin file (the NAVM record's NVNM subrecord) instead of waiting for the navmesh's
// cell to load. The plugin file is read by skqe (github.com/cecell/skyrim-query-engine, GPL-3.0, linked into the DLL), the user's
// verified plugin reader; nothing here parses plugin bytes. No game code: the unit tests and the probe tool link this too.
// Spec/measurements: docs/research/navmesh-from-plugin.md in the workspace.
namespace NavmeshFile
{
	// One navmesh and triangle to read from one plugin file.
	struct Request
	{
		std::string   owner;    // the plugin that defines the navmesh form (its file name, as the entry wrote it)
		std::uint32_t localId{ 0 };  // the form ID inside that plugin (0x7A2B1; for an ESL the low 12 bits count)
		std::uint32_t triangle{ 0 };
	};

	enum class Status
	{
		kOk,          // `centroid` is the triangle's centre
		kNoRecord,    // the plugin has no (undeleted) NAVM record of that form: the entry is invalid
		kBadTriangle, // the record has no such triangle (or it is deleted, or points at a vertex that isn't there): invalid
		kReadFailed   // the file or the record could not be read at all: nothing is known; the caller falls back to the cell-load path
	};

	struct Result
	{
		Status                status{ Status::kReadFailed };
		std::string           reason;  // for every status but kOk
		std::array<float, 3>  centroid{};
		std::uint32_t         triangleCount{ 0 };
		std::uint32_t         vertexCount{ 0 };
		double                milliseconds{ 0.0 };  // reading and decoding this record
	};

	struct Report
	{
		std::vector<Result> results;  // one per request, in order
		std::string         error;    // the file could not be opened (every result is then kReadFailed)
		double              openMilliseconds{ 0.0 };  // opening the plugin (mapping it and indexing its records)
		double              totalMilliseconds{ 0.0 };
	};

	// Opens the plugin (a full path) once and answers every request. Safe to call from a worker thread.
	Report Read(const std::filesystem::path& a_plugin, const std::vector<Request>& a_requests);

	// The same on a plugin held in memory (the unit tests build small ones). a_name is the plugin's file name.
	Report ReadMemory(const std::uint8_t* a_bytes, std::size_t a_size, std::string_view a_name, const std::vector<Request>& a_requests);

	// The centre of triangle a_triangle of a navmesh given as vertices (x, y, z each) and triangles (three vertex indices each):
	// kOk, kBadTriangle, never anything else. The part of Read that doesn't touch a file, so the tests reach it directly.
	Result CentroidOf(std::span<const std::array<float, 3>> a_vertices, std::span<const std::array<std::uint32_t, 4>> a_triangles /* v0, v1, v2, flags */,
		std::uint32_t a_triangle);

	// Triangle flag bit "deleted" in the NVNM triangle record (the same bit the game's runtime triangle uses).
	inline constexpr std::uint32_t kTriangleDeleted = 1u << 3;
}
