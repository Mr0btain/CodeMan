#pragma once

// SHA-256, for checking downloads against the checksums packs give for them

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace cm {

class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t size);
    void update(std::string_view data) { update(data.data(), data.size()); }
    /** The digest, as 64 lower-case hex digits. Call once */
    std::string hex();

private:
    void block(const std::uint8_t* data);

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t length_ = 0;
};

/** A file's SHA-256 in hex, or nothing if it can't be read */
std::optional<std::string> sha256File(const std::filesystem::path& path);

} // namespace cm
