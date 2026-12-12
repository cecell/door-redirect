#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

// Game-free helpers for finding the exterior cell a hand-written destination names (Game.cpp, see
// docs/research/exterior-cell-lookup-1.7.104.md), so the unit tests can run them.
namespace ExteriorGrid
{
	inline constexpr float kCellSize = 4096.0f;

	// The grid index of a world coordinate: floor(pos / 4096). Empty when it doesn't fit the engine's signed 16-bit index
	// (or isn't a number).
	inline std::optional<std::int16_t> Index(float a_coordinate)
	{
		const auto cell = std::floor(a_coordinate / kCellSize);
		if (!std::isfinite(cell) || cell < -32768.0f || cell > 32767.0f) {
			return std::nullopt;
		}
		return static_cast<std::int16_t>(cell);
	}

	// Whether a worldspace's bounds contain the grid cell. The bounds come from the worldspace form (min/max x,y); the
	// scale they are kept in (cell indices as in the plugin, or world units) is not verified, so it is guessed from the
	// size: values beyond +-1024 can only be world units. An all-zero box means "no bounds" and contains everything. One
	// cell of slack, because the engine makes the final call (it answers "no such cell" for a grid outside its own data).
	inline bool BoundsContain(float a_minX, float a_minY, float a_maxX, float a_maxY, std::int32_t a_gridX, std::int32_t a_gridY)
	{
		if (!std::isfinite(a_minX) || !std::isfinite(a_minY) || !std::isfinite(a_maxX) || !std::isfinite(a_maxY)) {
			return true;
		}
		const float biggest = std::max({ std::fabs(a_minX), std::fabs(a_minY), std::fabs(a_maxX), std::fabs(a_maxY) });
		if (biggest == 0.0f) {
			return true;
		}
		const float scale = biggest > 1024.0f ? 1.0f / kCellSize : 1.0f;
		const float minX = std::floor(a_minX * scale) - 1.0f;
		const float minY = std::floor(a_minY * scale) - 1.0f;
		const float maxX = std::floor(a_maxX * scale) + 1.0f;
		const float maxY = std::floor(a_maxY * scale) + 1.0f;
		return static_cast<float>(a_gridX) >= minX && static_cast<float>(a_gridX) <= maxX && static_cast<float>(a_gridY) >= minY &&
		       static_cast<float>(a_gridY) <= maxY;
	}
}
