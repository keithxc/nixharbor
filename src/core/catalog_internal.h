#pragma once

#include "catalog.h"
#include <array>
#include <chrono>
#include <string_view>
#include <optional>

// Internal validation seam: tests use ephemeral keys, never a production trust override.
namespace nh::catalog_detail {
using PublicKey = std::array<unsigned char, 32>;
inline constexpr PublicKey trustAnchor = {0xce, 0x12, 0x78, 0xe6, 0xee, 0xbd, 0x30, 0x33, 0x31, 0x6f, 0x37,
                                          0xc5, 0x7b, 0x7b, 0xf7, 0x27, 0x97, 0x35, 0x1d, 0xb9, 0x8f, 0xde,
                                          0xff, 0xcd, 0x66, 0xc6, 0xe2, 0xc7, 0xd8, 0x98, 0x3e, 0x7c};
inline constexpr std::string_view recipeRevision = "f13cc2263db2091fb4650f8029eb334455cbde33";
using Clock = std::chrono::system_clock;
struct Identity {
    std::uint64_t version;
    // Lowercase SHA-256 of the authenticated bytes (CLI convention), and of
    // the actual 32-byte Ed25519 public key, respectively.
    std::string sha256, keyId;
};
std::optional<Identity> verifiedIdentity(const Catalog&);
Catalog validateBytes(const std::string& bytes, Clock::time_point now);
Catalog load(const std::filesystem::path& data, const std::filesystem::path& state, const PublicKey& key,
             Clock::time_point now);
} // namespace nh::catalog_detail
