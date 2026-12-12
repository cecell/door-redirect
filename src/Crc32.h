#pragma once

// CRC-32 (IEEE 802.3 / zlib, reflected polynomial 0xEDB88320): the value LOOT and xEdit show for a plugin.
namespace Crc32
{
	// Continue a CRC over more bytes. Start with a_crc = 0.
	std::uint32_t Update(std::uint32_t a_crc, const void* a_data, std::size_t a_size);

	// The CRC of a whole file, or nullopt if it can't be read.
	std::optional<std::uint32_t> OfFile(const std::filesystem::path& a_path);
}
