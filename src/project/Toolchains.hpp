#pragma once

// Toolchains: the C and C++ compilers CodeMan can configure a CMake project with.
//
// - GCC and Clang: g++ and clang++ on PATH, with or without a version suffix (g++-13, clang++-18), each with the C
//   compiler beside it. Links to the same compiler are one toolchain.
// - MSVC (Windows): Visual Studio installations from vswhere, each with its vcvarsall.bat. Its compilers only work in
//   the developer environment that vcvarsall sets up, so CodeMan captures that once (`vcvarsall x64 && set`) and
//   gives it to cmake, the build and the tests.
// - Ninja and Make, for the generator.

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cm {

using Environment = std::vector<std::pair<std::string, std::string>>;

struct Toolchain {
    enum class Kind { GCC, Clang, MSVC };
    /** For settings: "gcc", "gcc-13", "clang-18", "msvc-17.9" */
    std::string id;
    /** For people: "GCC 13.2.0", "Clang 18.1.3", "Visual Studio Community 2022 (17.9)" */
    std::string name;
    Kind kind = Kind::GCC;
    std::string version;
    std::filesystem::path cCompiler;
    std::filesystem::path cxxCompiler;
    /** MSVC: vcvarsall.bat */
    std::filesystem::path vcvars;
};

/** The version in [output] of `cc --version`, and whether it's Clang; empty if it isn't GCC or Clang */
std::string parseCompilerVersion(std::string_view output, Toolchain::Kind* kind = nullptr);

/** The toolchains on this system, GCC first, then Clang, then MSVC; newest first within each */
std::vector<Toolchain> detectToolchains();

/** The toolchain with [id], from [all]; null if it isn't there */
const Toolchain* findToolchain(const std::vector<Toolchain>& all, const std::string& id);

/** `set`'s output (NAME=value lines) as variables */
Environment parseSetOutput(std::string_view output);

/** MSVC's developer environment from its vcvarsall.bat (slow: seconds); empty on failure or for other toolchains */
Environment toolchainEnvironment(const Toolchain& toolchain);

/** "-DCMAKE_C_COMPILER=..." and "-DCMAKE_CXX_COMPILER=..." for a GCC or Clang toolchain; none for MSVC */
std::vector<std::string> toolchainCacheArguments(const Toolchain& toolchain);

} // namespace cm
