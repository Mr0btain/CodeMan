#include "project/JavaProject.hpp"
#include "project/NewProject.hpp"

#include "TempDir.hpp"

#include <doctest/doctest.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <tuple>

namespace fs = std::filesystem;

namespace {

std::string read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

cm::NewProject project(cm::NewProjectLanguage language, cm::NewProjectBuild build, const fs::path& location,
                       const std::string& name = "hello-world")
{
    cm::NewProject p;
    p.language = language;
    p.build = build;
    p.name = name;
    p.location = location;
    p.package = "org.demo.app";
    p.javaRelease = 21;
    return p;
}

} // namespace

TEST_CASE("new project names and packages")
{
    CHECK(cm::checkProjectName("hello-world").empty());
    CHECK(cm::checkProjectName("v2.app_x").empty());
    CHECK_FALSE(cm::checkProjectName("").empty());
    CHECK_FALSE(cm::checkProjectName("-x").empty());
    CHECK_FALSE(cm::checkProjectName(".hidden").empty());
    CHECK_FALSE(cm::checkProjectName("a b").empty());
    CHECK_FALSE(cm::checkProjectName("a/b").empty());
    CHECK_FALSE(cm::checkProjectName("..").empty());
    CHECK_FALSE(cm::checkProjectName("x.").empty());
    CHECK_FALSE(cm::checkProjectName(std::string(65, 'a')).empty());

    CHECK(cm::checkPackage("com.example").empty());
    CHECK(cm::checkPackage("a_1.b").empty());
    CHECK_FALSE(cm::checkPackage("").empty());
    CHECK_FALSE(cm::checkPackage("com..x").empty());
    CHECK_FALSE(cm::checkPackage("com.1x").empty());
    CHECK_FALSE(cm::checkPackage("com.example.").empty());
    CHECK_FALSE(cm::checkPackage("com-x").empty());
    CHECK(cm::checkPackage("com.class").find("keyword") != std::string::npos);
    CHECK(cm::checkPackage("com.fun").find("keyword") != std::string::npos); // Kotlin's

    CHECK(cm::buildsFor(cm::NewProjectLanguage::Java).size() == 2);
    CHECK(cm::buildsFor(cm::NewProjectLanguage::Kotlin) == std::vector{cm::NewProjectBuild::Gradle});
    CHECK(cm::buildsFor(cm::NewProjectLanguage::Cpp) == std::vector{cm::NewProjectBuild::CMake});
}

TEST_CASE("a new project's folder")
{
    TempDir dir;
    auto p = project(cm::NewProjectLanguage::Kotlin, cm::NewProjectBuild::Maven, dir.path);
    CHECK(cm::checkNewProject(p).find("aren't built with Maven") != std::string::npos);
    p.build = cm::NewProjectBuild::Gradle;
    CHECK(cm::checkNewProject(p).empty());
    p.javaRelease = 11;
    CHECK(cm::checkNewProject(p).find("17 or newer") != std::string::npos);
    p.javaRelease = 21;
    p.location = "relative";
    CHECK_FALSE(cm::checkNewProject(p).empty());
    p.location = dir.path;
    dir.write("hello-world/something.txt", "x");
    CHECK(cm::checkNewProject(p).find("isn't empty") != std::string::npos);
    // An empty folder will do
    fs::remove(dir.path / "hello-world/something.txt");
    CHECK(cm::checkNewProject(p).empty());
    dir.write("file", "x");
    p.location = dir.path / "file";
    CHECK(cm::checkNewProject(p).find("isn't a folder") != std::string::npos);
}

TEST_CASE("new C++ projects")
{
    TempDir dir;
    auto p = project(cm::NewProjectLanguage::Cpp, cm::NewProjectBuild::CMake, dir.path, "my.tool");
    p.package = ""; // not asked for C++
    std::string error;
    fs::path main;
    REQUIRE(cm::createProject(p, error, &main));
    CHECK(main == dir.path / "my.tool/src/main.cpp");
    const std::string cmake = read(dir.path / "my.tool/CMakeLists.txt");
    CHECK(cmake.find("project(my_tool LANGUAGES CXX)") != std::string::npos);
    CHECK(cmake.find("add_executable(my_tool src/main.cpp)") != std::string::npos);
    CHECK(cmake.find("add_test(") != std::string::npos);
    CHECK(fs::is_regular_file(dir.path / "my.tool/tests/greeting_test.cpp"));
    CHECK(read(dir.path / "my.tool/.gitignore").find("build/") != std::string::npos);
    CHECK(cm::newProjectWrapperCommand(p, "x").empty());
    // Not twice in the same place
    CHECK_FALSE(cm::createProject(p, error));
    CHECK(error.find("isn't empty") != std::string::npos);
}

TEST_CASE("new Java and Kotlin projects")
{
    TempDir dir;
    std::string error;
    fs::path main;

    auto gradle = project(cm::NewProjectLanguage::Java, cm::NewProjectBuild::Gradle, dir.path, "g");
    REQUIRE(cm::createProject(gradle, error, &main));
    CHECK(main == dir.path / "g/src/main/java/org/demo/app/App.java");
    CHECK(cm::javaPackageOf(read(main)) == "org.demo.app");
    CHECK(fs::is_regular_file(dir.path / "g/src/test/java/org/demo/app/AppTest.java"));
    cm::JavaBuild build = cm::detectJavaBuild(dir.path / "g");
    CHECK(build.kind == cm::JavaBuildKind::Gradle);
    CHECK(build.javaRelease == 21);
    CHECK(read(dir.path / "g/build.gradle.kts").find("mainClass = \"org.demo.app.App\"") != std::string::npos);
    const auto wrapper = cm::newProjectWrapperCommand(gradle, "/x/gradle");
    REQUIRE(wrapper.size() > 3);
    CHECK(wrapper[0] == "/x/gradle");
    CHECK(wrapper[1] == "wrapper");

    auto maven = project(cm::NewProjectLanguage::Java, cm::NewProjectBuild::Maven, dir.path, "m");
    maven.javaRelease = 25;
    REQUIRE(cm::createProject(maven, error));
    build = cm::detectJavaBuild(dir.path / "m");
    CHECK(build.kind == cm::JavaBuildKind::Maven);
    CHECK(build.javaRelease == 25);
    CHECK(read(dir.path / "m/pom.xml").find("<artifactId>m</artifactId>") != std::string::npos);
    // So Maven reads no .mvn from the folders around it
    CHECK(fs::is_directory(dir.path / "m/.mvn"));
    CHECK(!fs::exists(dir.path / "g/.mvn"));
    CHECK(cm::newProjectWrapperCommand(maven, "mvn")[0] == "mvn");

    auto kotlin = project(cm::NewProjectLanguage::Kotlin, cm::NewProjectBuild::Gradle, dir.path, "k");
    kotlin.javaRelease = 17;
    REQUIRE(cm::createProject(kotlin, error, &main));
    CHECK(main == dir.path / "k/src/main/kotlin/org/demo/app/Main.kt");
    CHECK(cm::kotlinMainClass(read(main), main) == "org.demo.app.MainKt");
    build = cm::detectJavaBuild(dir.path / "k");
    CHECK(build.kind == cm::JavaBuildKind::Gradle);
    CHECK(build.javaRelease == 17);
    CHECK(read(dir.path / "k/build.gradle.kts").find("JvmTarget.fromTarget(\"17\")") != std::string::npos);
}

TEST_CASE("every kind of new project, to build by hand (CODEMAN_TEST_NEW_PROJECTS: the folder)")
{
    const char* folder = std::getenv("CODEMAN_TEST_NEW_PROJECTS");
    if (!folder || !*folder)
        return;
    std::string error;
    for (const auto& [language, build, name] :
         {std::tuple{cm::NewProjectLanguage::Cpp, cm::NewProjectBuild::CMake, "cpp"},
          std::tuple{cm::NewProjectLanguage::Java, cm::NewProjectBuild::Gradle, "java-gradle"},
          std::tuple{cm::NewProjectLanguage::Java, cm::NewProjectBuild::Maven, "java-maven"},
          std::tuple{cm::NewProjectLanguage::Kotlin, cm::NewProjectBuild::Gradle, "kotlin"}}) {
        INFO(name);
        CHECK(cm::createProject(project(language, build, folder, name), error));
        INFO(error);
    }
}
