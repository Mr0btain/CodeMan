#pragma once

// A folder under the system's temp folder, removed when it goes out of scope

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

struct TempDir {
    std::filesystem::path path;

    TempDir()
    {
        std::random_device random;
        path = std::filesystem::temp_directory_path() / ("codeman-test-" + std::to_string(random()));
        std::filesystem::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    /** Writes [text] to [relative], making folders as needed; returns the full path */
    std::filesystem::path write(const std::string& relative, const std::string& text = "") const
    {
        const auto file = path / relative;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
        return file;
    }
};

inline std::string readAll(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
