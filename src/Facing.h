#pragma once

// 0.9 `door-facing` / `door-away` angle values: the player ends up facing exactly perpendicular to a door's plane. The maths only (no
// game), so the unit tests can run it; Placement.cpp and Game.cpp feed it from the loaded cell.
//
// Conventions (Skyrim): a heading is radians clockwise from north (+Y), so a direction (x, y) has heading atan2(x, y). A reference's
// rotation z is the same angle: its model's +Y axis points along heading z, i.e. along (sin z, cos z). A door's plane contains its
// local X and Z axes, so its normal is local +/-Y: (sin z, cos z) or the opposite.
namespace Facing
{
	inline constexpr float kPi = 3.14159265358979323846f;
	inline constexpr float kTwoPi = 2.0f * kPi;

	// The farthest a door may be from the arrival point to be the one `door-facing` / `door-away` use when none is named.
	inline constexpr float kNearestDoorRange = 1024.0f;

	// A heading brought into [0, 2 pi).
	float Normalize(float a_radians);

	// The door plane's normal for a door reference with rotation z a_doorRotZ: (sin z, cos z).
	struct Vec2
	{
		float x{ 0.0f };
		float y{ 0.0f };
	};
	Vec2 NormalOf(float a_doorRotZ);

	// The normal that points from the door towards the arrival point (a_arrival - a_door); the other one if the arrival point lies on
	// the plane exactly (dot product 0 or the points coincide): then the model's own +Y.
	Vec2 NormalTowards(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY);

	// "Away": the player faces away from the door, as if they had just walked out of it: along the normal that points from the door to
	// the arrival point. "Facing": the opposite heading, towards the door. Both in [0, 2 pi).
	float AwayHeading(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY);
	float FacingHeading(float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY);
	float Heading(bool a_away, float a_doorX, float a_doorY, float a_doorRotZ, float a_arrivalX, float a_arrivalY);

	// A candidate door for "the nearest door to the arrival point".
	struct DoorSpot
	{
		std::uint32_t id{ 0 };
		float         x{ 0.0f };
		float         y{ 0.0f };
		float         z{ 0.0f };
		float         rotZ{ 0.0f };
	};

	// The nearest of a_doors to the arrival point within a_range (distance in 3D; a tie goes to the lower form ID), or nullopt.
	std::optional<std::size_t> Nearest(std::span<const DoorSpot> a_doors, float a_x, float a_y, float a_z, float a_range = kNearestDoorRange);
}
