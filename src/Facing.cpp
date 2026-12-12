#include "Facing.h"

namespace Facing
{
	float Normalize(float a_radians)
	{
		if (!std::isfinite(a_radians)) {
			return 0.0f;
		}
		auto value = std::fmod(a_radians, kTwoPi);
		if (value < 0.0f) {
			value += kTwoPi;
		}
		return value >= kTwoPi ? 0.0f : value;
	}

	Vec2 NormalOf(float a_doorRotZ)
	{
		return { std::sin(a_doorRotZ), std::cos(a_doorRotZ) };
	}

	Vec2 NormalTowards(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY)
	{
		const auto normal = NormalOf(a_doorRotZ);
		const auto dot = normal.x * (a_arrivalX - a_doorX) + normal.y * (a_arrivalY - a_doorY);
		return dot < 0.0f ? Vec2{ -normal.x, -normal.y } : normal;
	}

	float AwayHeading(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY)
	{
		const auto normal = NormalTowards(a_doorX, a_doorY, a_doorRotZ, a_arrivalX, a_arrivalY);
		return Normalize(std::atan2(normal.x, normal.y));
	}

	float FacingHeading(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY)
	{
		return Normalize(AwayHeading(a_doorX, a_doorY, a_doorRotZ, a_arrivalX, a_arrivalY) + kPi);
	}

	float Heading(bool a_away, float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY)
	{
		return a_away ? AwayHeading(a_doorX, a_doorY, a_doorRotZ, a_arrivalX, a_arrivalY) : FacingHeading(a_doorX, a_doorY, a_doorRotZ, a_arrivalX, a_arrivalY);
	}

	std::optional<std::size_t> Nearest(std::span<const DoorSpot> a_doors, float a_x, float a_y, float a_z, float a_range)
	{
		std::optional<std::size_t> best;
		float                      bestDistance = 0.0f;
		for (std::size_t i = 0; i < a_doors.size(); ++i) {
			const auto& d = a_doors[i];
			const auto  dx = d.x - a_x, dy = d.y - a_y, dz = d.z - a_z;
			const auto  distance = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (!(distance <= a_range)) {
				continue;
			}
			if (!best || distance < bestDistance || (distance == bestDistance && d.id < a_doors[*best].id)) {
				best = i;
				bestDistance = distance;
			}
		}
		return best;
	}
}
