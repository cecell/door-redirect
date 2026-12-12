#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <unordered_map>

// Game-free pieces of the route-planner hook (Hooks.cpp), so the unit tests can run them.
namespace PlannerGuard
{
	// An exterior cell's grid index is a signed 16-bit number (Game::ExteriorCell), 4096 units per cell.
	inline constexpr float kMaxHorizontal = 32768.0f * 4096.0f;
	// Generous: far above any real interior or exterior height, far below where float precision becomes the issue.
	inline constexpr float kMaxVertical = 1.0e6f;

	// A position that may be handed to the engine's pathing code: finite (a NaN/Inf reaching the path follower can freeze
	// the game, see docs/research/npc-pathing-mods-survey.md) and inside the world's coordinate range.
	inline bool PositionOk(float a_x, float a_y, float a_z)
	{
		return std::isfinite(a_x) && std::isfinite(a_y) && std::isfinite(a_z) && std::fabs(a_x) < kMaxHorizontal && std::fabs(a_y) < kMaxHorizontal &&
		       std::fabs(a_z) <= kMaxVertical;
	}

	// Reverse search (0.5): does a door's destination lead into the cell X? A destination is either an interior (its cell
	// form ID) or an exterior position (the form ID of the exterior cell at that position, 0 = unknown). X is 0 when the
	// door's own cell is unknown, which never matches.
	inline bool DestinationIsCell(std::uint32_t a_destInterior, std::uint32_t a_destExteriorCell, std::uint32_t a_cell)
	{
		if (a_cell == 0) {
			return false;
		}
		return a_destInterior != 0 ? a_destInterior == a_cell : a_destExteriorCell == a_cell;
	}

	// Reverse search (0.5): the edge "goal-side door D -> spot in front of its vanilla partner L" is dropped when L is
	// redirected for NPCs somewhere other than D's cell (the NPC would walk to L and arrive elsewhere). When L is not
	// redirected, or its redirect really leads into D's cell, the vanilla edge stays.
	inline bool DropReverseEdge(bool a_partnerRedirectedForNpcs, bool a_partnerLeadsIntoDoorCell)
	{
		return a_partnerRedirectedForNpcs && !a_partnerLeadsIntoDoorCell;
	}

	// "Was this key marked within the last a_window?" with the value stored by the latest mark (ghost-door tracing:
	// partner door -> the redirected door whose NPC use marked it).
	class RecentMarks
	{
	public:
		using Clock = std::chrono::steady_clock;

		void Mark(std::uint32_t a_key, std::uint32_t a_source, Clock::time_point a_now)
		{
			const std::scoped_lock lock{ _lock };
			for (auto it = _marks.begin(); it != _marks.end();) {
				it = a_now - it->second.when > kKeep ? _marks.erase(it) : std::next(it);
			}
			_marks[a_key] = { a_now, a_source };
		}

		std::optional<std::uint32_t> Recent(std::uint32_t a_key, Clock::time_point a_now, Clock::duration a_window) const
		{
			const std::scoped_lock lock{ _lock };
			const auto             it = _marks.find(a_key);
			if (it == _marks.end() || a_now - it->second.when > a_window) {
				return std::nullopt;
			}
			return it->second.source;
		}

		void Clear()
		{
			const std::scoped_lock lock{ _lock };
			_marks.clear();
		}

	private:
		struct Mark_
		{
			Clock::time_point when;
			std::uint32_t     source{ 0 };
		};
		static constexpr std::chrono::seconds kKeep{ 60 };

		mutable std::mutex                          _lock;
		std::unordered_map<std::uint32_t, Mark_>    _marks;
	};

	// "At most once per key per interval" for log lines written from AI threads. Only touched when a line would be
	// written, never on the hot path. An interval of duration::max() means once per key, ever.
	class Throttle
	{
	public:
		using Clock = std::chrono::steady_clock;

		bool Allow(std::uint32_t a_key, Clock::time_point a_now, Clock::duration a_interval)
		{
			const std::scoped_lock lock{ _lock };
			const auto [it, inserted] = _last.try_emplace(a_key, a_now);
			if (inserted) {
				return true;
			}
			if (a_interval != Clock::duration::max() && a_now - it->second >= a_interval) {
				it->second = a_now;
				return true;
			}
			return false;
		}

		void Clear()
		{
			const std::scoped_lock lock{ _lock };
			_last.clear();
		}

	private:
		std::mutex                                  _lock;
		std::unordered_map<std::uint32_t, Clock::time_point> _last;
	};
}
