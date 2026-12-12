#include "Crc32.h"

namespace Crc32
{
	namespace
	{
		// Slicing-by-8 tables: big plugins (Skyrim.esm is ~250 MB) take well under a second.
		struct Tables
		{
			std::uint32_t t[8][256]{};

			Tables()
			{
				for (std::uint32_t i = 0; i < 256; ++i) {
					std::uint32_t c = i;
					for (int k = 0; k < 8; ++k) {
						c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
					}
					t[0][i] = c;
				}
				for (std::uint32_t i = 0; i < 256; ++i) {
					for (int s = 1; s < 8; ++s) {
						t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xFF];
					}
				}
			}
		};

		const Tables& Get()
		{
			static const Tables tables;
			return tables;
		}
	}

	std::uint32_t Update(std::uint32_t a_crc, const void* a_data, std::size_t a_size)
	{
		const auto& t = Get().t;
		auto*       p = static_cast<const std::uint8_t*>(a_data);
		std::uint32_t c = ~a_crc;
		while (a_size >= 8) {
			std::uint32_t lo, hi;
			std::memcpy(&lo, p, 4);
			std::memcpy(&hi, p + 4, 4);
			lo ^= c;
			c = t[7][lo & 0xFF] ^ t[6][(lo >> 8) & 0xFF] ^ t[5][(lo >> 16) & 0xFF] ^ t[4][lo >> 24] ^
			    t[3][hi & 0xFF] ^ t[2][(hi >> 8) & 0xFF] ^ t[1][(hi >> 16) & 0xFF] ^ t[0][hi >> 24];
			p += 8;
			a_size -= 8;
		}
		while (a_size--) {
			c = t[0][(c ^ *p++) & 0xFF] ^ (c >> 8);
		}
		return ~c;
	}

	std::optional<std::uint32_t> OfFile(const std::filesystem::path& a_path)
	{
		std::ifstream in(a_path, std::ios::binary);
		if (!in) {
			return std::nullopt;
		}
		std::vector<char> buffer(1 << 20);
		std::uint32_t     crc = 0;
		while (in) {
			in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			const auto got = in.gcount();
			if (got > 0) {
				crc = Update(crc, buffer.data(), static_cast<std::size_t>(got));
			}
		}
		if (in.bad()) {
			return std::nullopt;
		}
		return crc;
	}
}
