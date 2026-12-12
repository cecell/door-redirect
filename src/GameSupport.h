#pragma once

#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <string>

// Which game versions DoorRedirect supports (user decision 2026-12-11: exactly Skyrim AE 1.6.1170 and 1.7.104).
// Every engine address, call-site offset, vtable slot and prologue the hooks use was compared between the two builds
// (docs/research/door-redirect-1.6.1170-port.md): they are identical (0.7b: except the late sites of function 30933, see
// SearchOffset below), so there is no per-version value table beyond that one; the
// install-time checks in Hooks.cpp and ConsoleHook.cpp stay on and run on both builds. A version outside this list
// installs nothing (main.cpp) and tells the player once after a save loads.
//
// No game headers here, so the unit tests can use it.
namespace GameSupport
{
	struct Version
	{
		unsigned major{ 0 };
		unsigned minor{ 0 };
		unsigned patch{ 0 };
		unsigned build{ 0 };

		constexpr bool operator==(const Version&) const = default;
	};

	inline constexpr std::array<Version, 2> kSupported{ { { 1, 6, 1170, 0 }, { 1, 7, 104, 0 } } };

	constexpr bool IsSupported(const Version& a_version)
	{
		for (const auto& supported : kSupported) {
			if (a_version == supported) {
				return true;
			}
		}
		return false;
	}

	// "1.7.104": the game's version without a trailing ".0" build number.
	inline std::string VersionText(const Version& a_version)
	{
		auto text = std::format("{}.{}.{}", a_version.major, a_version.minor, a_version.patch);
		if (a_version.build != 0) {
			text += std::format(".{}", a_version.build);
		}
		return text;
	}

	// "1.6.1170 and 1.7.104"
	inline std::string SupportedText()
	{
		std::string text;
		for (std::size_t i = 0; i < kSupported.size(); ++i) {
			if (i != 0) {
				text += i + 1 == kSupported.size() ? " and " : ", ";
			}
			text += VersionText(kSupported[i]);
		}
		return text;
	}

	// 0.7b: TeleportDoorSearch::GetNeighbors (ID 30933) is the one function that differs between the two builds
	// (docs/research/door-prompt-and-coarse-search.md section 2.1): from +0x31D on, 1.6.1170's code sits 7 bytes lower than
	// 1.7.104's (the new node's two zero-init stores are missing). The 1.6.1170 offset of a site is its 1.7.104 offset minus 7
	// when that is >= 0x31D. nullopt = a version that isn't supported: nothing is hooked there.
	inline constexpr std::size_t kSearchLateStart = 0x31D;
	inline constexpr std::size_t kSearchLateShift = 7;

	constexpr std::optional<std::size_t> SearchOffset(const Version& a_version, std::size_t a_offset17)
	{
		if (a_version == Version{ 1, 7, 104, 0 }) {
			return a_offset17;
		}
		if (a_version == Version{ 1, 6, 1170, 0 }) {
			return a_offset17 >= kSearchLateStart ? a_offset17 - kSearchLateShift : a_offset17;
		}
		return std::nullopt;
	}

	// The one notification the player sees on an unsupported version.
	inline std::string UnsupportedNotice(const Version& a_version)
	{
		return std::format("DoorRedirect: game version {} isn't supported ({} are). Doors work normally.", VersionText(a_version), SupportedText());
	}
}
