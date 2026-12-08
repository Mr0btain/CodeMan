#include "project/RunConfigs.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;
using Args = std::vector<std::string>;

TEST_CASE("program arguments split as a shell would")
{
    CHECK(cm::splitArguments("") == Args{});
    CHECK(cm::splitArguments("  a  b\tc ") == Args{"a", "b", "c"});
    CHECK(cm::splitArguments(R"(--name "two words" 'it''s' x\ y)") == Args{"--name", "two words", "its", "x y"});
    CHECK(cm::splitArguments(R"("a \"q\" \n" '' "")") == Args{"a \"q\" \\n", "", ""});
    CHECK(cm::splitArguments(R"(pre"mid"post)") == Args{"premidpost"});
}

TEST_CASE("environment variables")
{
    using Env = std::vector<std::pair<std::string, std::string>>;
    CHECK(cm::parseEnvironment("A=1; B = two words ;=skip;nothing\nC=x=y") ==
          Env{{"A", "1"}, {"B", " two words"}, {"C", "x=y"}});
    CHECK(cm::parseEnvironment("") == Env{});
}

TEST_CASE("a configuration for each executable, kept in step with the targets")
{
    cm::CMakeModel model;
    model.targets = {{.name = "lib", .type = "STATIC_LIBRARY"}, {.name = "app", .type = "EXECUTABLE"},
                     {.name = "tool", .type = "EXECUTABLE"}};
    std::vector<cm::RunConfiguration> configs;
    cm::syncRunConfigurations(configs, model);
    REQUIRE(configs.size() == 2);
    CHECK(configs[0].name == "app");
    CHECK(configs[1].target == "tool");

    // The user's own stays when its target goes; a generated one goes
    configs[0].arguments = "--fast";
    configs[0].generated = false;
    configs.push_back({.name = "tool", .target = "gone", .generated = false});
    model.targets.pop_back();
    cm::syncRunConfigurations(configs, model);
    REQUIRE(configs.size() == 2);
    CHECK(configs[0].arguments == "--fast");
    CHECK(configs[1].target == "gone");

    // A new target whose name is taken gets a number
    model.targets.push_back({.name = "tool", .type = "EXECUTABLE"});
    cm::syncRunConfigurations(configs, model);
    REQUIRE(configs.size() == 3);
    CHECK(configs[2].name == "tool (2)");
    CHECK(configs[2].target == "tool");

    const cm::RunConfiguration back = cm::RunConfiguration::fromJson(configs[0].toJson());
    CHECK(back == configs[0]);
}

TEST_CASE("Java and Kotlin main classes, kept apart")
{
    std::vector<cm::RunConfiguration> configs;
    cm::syncJavaConfigurations(configs, {{"demo.Greeter", "app", {}}});
    cm::syncJavaConfigurations(configs, {{"demo.MainKt", {}, "src/main/kotlin/demo/Main.kt"}}, "kotlin");
    REQUIRE(configs.size() == 2);
    CHECK(configs[0].name == "Greeter");
    CHECK_FALSE(configs[0].kotlin());
    CHECK(configs[1].name == "MainKt");
    CHECK(configs[1].kotlin());
    CHECK(configs[1].java()); // a JVM program
    // JDT LS's list says nothing of Kotlin's, and Kotlin's nothing of Java's
    cm::syncJavaConfigurations(configs, {});
    REQUIRE(configs.size() == 1);
    CHECK(configs[0].mainClass == "demo.MainKt");
    cm::syncJavaConfigurations(configs, {}, "kotlin");
    CHECK(configs.empty());
    // The language is kept with the session
    cm::RunConfiguration k;
    k.name = "MainKt";
    k.mainClass = "demo.MainKt";
    k.language = "kotlin";
    CHECK(cm::RunConfiguration::fromJson(k.toJson()) == k);
}

TEST_CASE("the working folder")
{
    cm::RunConfiguration c;
    CHECK(cm::runWorkingDir(c, "/p", "/p/build/app") == fs::path("/p/build"));
    c.workingDir = "data";
    CHECK(cm::runWorkingDir(c, "/p", "/p/build/app") == fs::path("/p/data"));
    c.workingDir = "/tmp/x";
    CHECK(cm::runWorkingDir(c, "/p", "/p/build/app") == fs::path("/tmp/x"));
}

#ifndef _WIN32
#include "core/Process.hpp"

TEST_CASE("a process gets the environment it's given")
{
    auto process = cm::Process::start({"sh", "-c", "echo \"$CM_TEST_VALUE|$HOME\""},
                                      cm::ProcessOptions{.environment = {{"CM_TEST_VALUE", "first"}, {"CM_TEST_VALUE", "it works"}}});
    REQUIRE(process);
    std::string out;
    char buffer[256];
    while (const std::size_t n = process->read(buffer, sizeof buffer))
        out.append(buffer, n);
    CHECK(process->wait() == 0);
    const char* home = std::getenv("HOME");
    CHECK(out == "it works|" + std::string(home ? home : "") + "\n");
}
#endif
