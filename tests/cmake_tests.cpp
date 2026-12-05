#include "project/CMake.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

#include <cstdlib>

namespace fs = std::filesystem;

TEST_CASE("without presets, a project gets CLion's Debug profile")
{
    TempDir dir;
    dir.write("CMakeLists.txt", "project(x)\n");
    CHECK(cm::isCMakeProject(dir.path));
    CHECK_FALSE(cm::isCMakeProject(dir.path / "nowhere"));
    const auto profiles = cm::cmakeProfiles(dir.path);
    REQUIRE(profiles.size() == 1);
    CHECK(profiles[0].name == "Debug");
    CHECK_FALSE(profiles[0].preset);
    CHECK(profiles[0].buildDir == dir.path / "cmake-build-debug");
    const auto command = cm::cmakeConfigureCommand("cmake", dir.path, profiles[0], true);
    CHECK(command == std::vector<std::string>{"cmake", "-S", dir.path.string(), "-B", (dir.path / "cmake-build-debug").string(),
                                              "-DCMAKE_BUILD_TYPE=Debug", "-G", "Ninja", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"});
    // A build folder keeps its generator
    dir.write("cmake-build-debug/CMakeCache.txt", "");
    CHECK(cm::cmakeConfigureCommand("cmake", dir.path, profiles[0], true).size() == command.size() - 2);
}

TEST_CASE("configure presets: inheritance across both files, macros and conditions")
{
    TempDir dir;
    dir.write("CMakeLists.txt", "project(x)\n");
    dir.write("CMakePresets.json", R"({ "version": 6, "configurePresets": [
        { "name": "base", "hidden": true, "binaryDir": "${sourceDir}/build/${presetName}", "generator": "Ninja" },
        { "name": "debug", "inherits": "base", "displayName": "Debug build", "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug" } },
        { "name": "rel", "inherits": ["base"], "binaryDir": "out/rel",
          "cacheVariables": { "CMAKE_BUILD_TYPE": { "type": "STRING", "value": "Release" } } },
        { "name": "mars", "inherits": "base", "condition": { "type": "equals", "lhs": "${hostSystemName}", "rhs": "Mars" } },
        { "name": "here", "inherits": "base",
          "condition": { "type": "anyOf", "conditions": [ { "type": "inList", "string": "${hostSystemName}",
                                                             "list": ["Linux", "Darwin", "Windows"] } ] } },
        { "name": "nowhere" }
    ]})");
    dir.write("CMakeUserPresets.json", R"({ "version": 6, "configurePresets": [
        { "name": "mine", "inherits": "debug", "binaryDir": "$env{CODEMAN_TEST_BUILD}/mine" },
        { "name": "orphan", "inherits": "missing", "binaryDir": "o" }
    ]})");
#ifdef _WIN32
    _putenv_s("CODEMAN_TEST_BUILD", (dir.path / "elsewhere").string().c_str());
#else
    setenv("CODEMAN_TEST_BUILD", (dir.path / "elsewhere").string().c_str(), 1);
#endif
    std::vector<std::string> errors;
    const auto profiles = cm::cmakeProfiles(dir.path, &errors);
    std::string names;
    for (const auto& p : profiles)
        names += p.name + " ";
    CHECK(names == "debug rel here mine orphan ");
    CHECK(profiles[0].displayName == "Debug build");
    CHECK(profiles[0].buildDir == dir.path / "build/debug");
    CHECK(profiles[0].buildType == "Debug");
    CHECK(profiles[1].buildDir == dir.path / "out/rel");
    CHECK(profiles[1].buildType == "Release");
    CHECK(profiles[3].buildDir == dir.path / "elsewhere/mine");
    CHECK(profiles[3].buildType == "Debug"); // from debug, which it inherits
    std::string all;
    for (const auto& e : errors)
        all += e + "\n";
    CHECK(all.find("nowhere has no binaryDir") != std::string::npos);
    CHECK(all.find("inherits missing") != std::string::npos);
    CHECK(cm::cmakeConfigureCommand("cmake", dir.path, profiles[0], true) ==
          std::vector<std::string>{"cmake", "-S", dir.path.string(), "--preset", "debug", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"});

    // Broken JSON: said, and the default profile instead
    dir.write("CMakePresets.json", "{ nope");
    dir.write("CMakeUserPresets.json", "{}");
    errors.clear();
    CHECK(cm::cmakeProfiles(dir.path, &errors)[0].name == "Debug");
    CHECK(errors.size() == 1);
}

TEST_CASE("the File API reply gives targets, sources, artifacts and CMake files")
{
    TempDir dir;
    const fs::path build = dir.path / "build";
    CHECK(!cm::readCMakeReply(build, dir.path).ok);
    const std::string reply = (build / ".cmake/api/v1/reply").string();
    dir.write("build/.cmake/api/v1/reply/index-2025-01-01T00-00-00-0000.json", R"({ "cmake": { "generator": { "name": "Old" } } })");
    dir.write("build/.cmake/api/v1/reply/index-2026-01-01T00-00-00-0000.json", R"({
        "cmake": { "generator": { "name": "Ninja" }, "version": { "string": "4.2.3" } },
        "reply": { "client-codeman": { "query.json": { "responses": [
            { "kind": "codemodel", "version": { "major": 2 }, "jsonFile": "codemodel.json" },
            { "kind": "cmakeFiles", "version": { "major": 1 }, "jsonFile": "files.json" } ] } } } })");
    dir.write("build/.cmake/api/v1/reply/codemodel.json", R"({ "configurations": [
        { "name": "Release", "targets": [] },
        { "name": "Debug", "targets": [ { "name": "lib", "jsonFile": "t-lib.json" }, { "name": "app", "jsonFile": "t-app.json" } ] } ] })");
    dir.write("build/.cmake/api/v1/reply/t-app.json", R"({ "name": "app", "type": "EXECUTABLE",
        "artifacts": [ { "path": "bin/app" } ], "paths": { "source": "src", "build": "src" },
        "sources": [ { "path": "src/main.cpp" }, { "path": "/abs/gen.cpp", "isGenerated": true } ] })");
    dir.write("build/.cmake/api/v1/reply/t-lib.json", R"({ "name": "lib", "type": "STATIC_LIBRARY", "sources": [], "paths": { "source": "." } })");
    dir.write("build/.cmake/api/v1/reply/files.json", R"({ "inputs": [
        { "path": "CMakeLists.txt" }, { "path": "cmake/deps.cmake", "isCMake": true },
        { "path": "/usr/share/cmake/Modules/X.cmake", "isExternal": true, "isCMake": true },
        { "path": "build/gen.cmake", "isGenerated": true } ] })");
    dir.write("build/compile_commands.json", "[]");
    const cm::CMakeModel model = cm::readCMakeReply(build, dir.path, "Debug");
    INFO(model.error);
    REQUIRE(model.ok);
    CHECK(model.generator == "Ninja");
    CHECK(model.cmakeVersion == "4.2.3");
    CHECK(model.configuration == "Debug");
    REQUIRE(model.targets.size() == 2);
    CHECK(model.targets[0].name == "app"); // executables first
    CHECK(model.targets[0].artifacts == std::vector<fs::path>{build / "bin/app"});
    CHECK(model.targets[0].sources == std::vector<fs::path>{dir.path / "src/main.cpp"});
    CHECK(model.targets[0].folder == dir.path / "src");
    CHECK(model.target("lib")->type == "STATIC_LIBRARY");
    CHECK(model.cmakeFiles == std::vector<fs::path>{dir.path / "CMakeLists.txt", dir.path / "cmake/deps.cmake"});
    CHECK(model.compileCommands == build / "compile_commands.json");
    CHECK(cm::describeTargetType("UTILITY") == "custom target");
}

TEST_CASE("this repository's own presets read as CMake reads them")
{
    const fs::path root = fs::path(__FILE__).parent_path().parent_path();
    std::vector<std::string> errors;
    const auto profiles = cm::cmakeProfiles(root, &errors);
    CHECK(errors.empty());
    bool debug = false;
    for (const auto& p : profiles)
        if (p.name == "debug")
            debug = p.buildDir == root / "build/debug" && p.buildType == "Debug";
    CHECK(debug);
}
