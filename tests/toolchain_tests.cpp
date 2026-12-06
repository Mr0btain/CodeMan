#include "project/Toolchains.hpp"

#include <doctest/doctest.h>

using Kind = cm::Toolchain::Kind;

TEST_CASE("compiler versions")
{
    Kind kind = Kind::MSVC;
    CHECK(cm::parseCompilerVersion("g++ (Ubuntu 13.2.0-23ubuntu4) 13.2.0\nCopyright", &kind) == "13.2.0");
    CHECK(kind == Kind::GCC);
    CHECK(cm::parseCompilerVersion("gcc (GCC) 14.1.1 20240522") == "14.1.1");
    CHECK(cm::parseCompilerVersion("g++.exe (Rev2, Built by MSYS2 project) 13.2.0") == "13.2.0");
    CHECK(cm::parseCompilerVersion("g++-15 (Ubuntu 15.2.0-16ubuntu1) 15.2.0") == "15.2.0");
    CHECK(cm::parseCompilerVersion("Ubuntu clang version 18.1.3 (1ubuntu1)\nTarget: x86_64", &kind) == "18.1.3");
    CHECK(kind == Kind::Clang);
    CHECK(cm::parseCompilerVersion("Apple clang version 15.0.0 (clang-1500.3.9.4)") == "15.0.0");
    CHECK(cm::parseCompilerVersion("clang version 19.1.0") == "19.1.0");
    CHECK(cm::parseCompilerVersion("bash: nope: command not found") == "");
}

TEST_CASE("the developer environment from set")
{
    const cm::Environment env = cm::parseSetOutput("INCLUDE=C:\\VC\\include;C:\\SDK\r\nPath=C:\\a;C:\\b\r\n=C:=C:\\\r\nnot a var\r\n");
    REQUIRE(env.size() == 2);
    CHECK(env[0] == std::pair<std::string, std::string>{"INCLUDE", "C:\\VC\\include;C:\\SDK"});
    CHECK(env[1].first == "Path");
}

TEST_CASE("toolchains on this system")
{
    const auto all = cm::detectToolchains();
    for (const cm::Toolchain& t : all) {
        CHECK_FALSE(t.id.empty());
        CHECK_FALSE(t.version.empty());
        CHECK(cm::findToolchain(all, t.id) == &t);
        if (t.kind != Kind::MSVC) {
            const auto args = cm::toolchainCacheArguments(t);
            CHECK(args.back() == "-DCMAKE_CXX_COMPILER=" + t.cxxCompiler.string());
        }
    }
    // Ids are unique
    for (std::size_t i = 0; i < all.size(); ++i)
        for (std::size_t j = i + 1; j < all.size(); ++j)
            CHECK(all[i].id != all[j].id);
    CHECK(cm::findToolchain(all, "nope") == nullptr);
}
