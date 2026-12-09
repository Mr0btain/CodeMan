#include "NewProject.hpp"

#include "core/Settings.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace cm {

namespace fs = std::filesystem;
namespace v = templateVersions;

namespace {

/** "com.example" -> "com/example" */
std::string packagePath(const std::string& package)
{
    std::string out = package;
    std::replace(out.begin(), out.end(), '.', '/');
    return out;
}

/** "hello-world" -> "Hello World", for a title */
std::string title(const std::string& name)
{
    std::string out;
    bool start = true;
    for (char c : name) {
        if (c == '-' || c == '_' || c == '.') {
            out += ' ';
            start = true;
        } else {
            out += start ? char(std::toupper(static_cast<unsigned char>(c))) : c;
            start = false;
        }
    }
    return out;
}

/** A CMake target name: the project's, with '.' made '_' */
std::string cmakeTarget(const std::string& name)
{
    std::string out = name;
    std::replace(out.begin(), out.end(), '.', '_');
    return out;
}

const std::set<std::string>& javaKeywords()
{
    static const std::set<std::string> words = {
        "abstract", "assert",   "boolean",   "break",     "byte",       "case",    "catch",     "char",   "class",
        "const",    "continue", "default",   "do",        "double",     "else",    "enum",      "extends", "final",
        "finally",  "float",    "for",       "goto",      "if",         "implements", "import", "instanceof", "int",
        "interface", "long",    "native",    "new",       "package",    "private", "protected", "public", "return",
        "short",    "static",   "strictfp",  "super",     "switch",     "synchronized", "this", "throw", "throws",
        "transient", "try",     "void",      "volatile",  "while",      "true",    "false",     "null",   "var",
        "record",   "yield",    "fun",       "val",       "object",     "is",      "in",        "as",     "typealias",
        "when"};
    return words;
}

std::vector<NewProjectFile> cppFiles(const NewProject& p)
{
    const std::string target = cmakeTarget(p.name);
    return {
        {"CMakeLists.txt",
         "cmake_minimum_required(VERSION 3.20)\n"
         "project(" + target + " LANGUAGES CXX)\n"
         "\n"
         "set(CMAKE_CXX_STANDARD 20)\n"
         "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
         "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n"
         "\n"
         "# The greeting, in a library the program and the test share\n"
         "add_library(greeting src/greeting.cpp)\n"
         "target_include_directories(greeting PUBLIC src)\n"
         "\n"
         "add_executable(" + target + " src/main.cpp)\n"
         "target_link_libraries(" + target + " PRIVATE greeting)\n"
         "\n"
         "enable_testing()\n"
         "add_executable(greeting_test tests/greeting_test.cpp)\n"
         "target_link_libraries(greeting_test PRIVATE greeting)\n"
         "add_test(NAME greeting COMMAND greeting_test)\n"},
        {"src/greeting.hpp",
         "#pragma once\n"
         "\n"
         "#include <string>\n"
         "\n"
         "/** \"Hello, <name>!\" */\n"
         "std::string greeting(const std::string& name);\n"},
        {"src/greeting.cpp",
         "#include \"greeting.hpp\"\n"
         "\n"
         "std::string greeting(const std::string& name)\n"
         "{\n"
         "    return \"Hello, \" + name + \"!\";\n"
         "}\n"},
        {"src/main.cpp",
         "#include \"greeting.hpp\"\n"
         "\n"
         "#include <iostream>\n"
         "\n"
         "int main()\n"
         "{\n"
         "    std::cout << greeting(\"World\") << '\\n';\n"
         "    return 0;\n"
         "}\n"},
        {"tests/greeting_test.cpp",
         "#include \"greeting.hpp\"\n"
         "\n"
         "#include <iostream>\n"
         "\n"
         "// A test is a program that fails (exits with something other than 0) when something's wrong\n"
         "int main()\n"
         "{\n"
         "    if (greeting(\"World\") != \"Hello, World!\") {\n"
         "        std::cerr << \"greeting(\\\"World\\\") is \\\"\" << greeting(\"World\") << \"\\\"\\n\";\n"
         "        return 1;\n"
         "    }\n"
         "    return 0;\n"
         "}\n"},
        {".gitignore", "build/\ncmake-build-*/\n.cache/\n"},
        {"README.md", "# " + title(p.name) + "\n\nA C++ program, built with CMake. Build it, run it, and run its test with CTest.\n"},
    };
}

std::string gradleSettings(const NewProject& p)
{
    return "rootProject.name = \"" + p.name + "\"\n";
}

std::vector<NewProjectFile> javaFiles(const NewProject& p)
{
    const std::string release = std::to_string(p.javaRelease);
    const std::string dir = packagePath(p.package);
    std::vector<NewProjectFile> files = {
        {"src/main/java/" + dir + "/App.java",
         "package " + p.package + ";\n"
         "\n"
         "public class App {\n"
         "    /** \"Hello, <name>!\" */\n"
         "    public static String greeting(String name) {\n"
         "        return \"Hello, \" + name + \"!\";\n"
         "    }\n"
         "\n"
         "    public static void main(String[] args) {\n"
         "        System.out.println(greeting(\"World\"));\n"
         "    }\n"
         "}\n"},
        {"src/test/java/" + dir + "/AppTest.java",
         "package " + p.package + ";\n"
         "\n"
         "import static org.junit.jupiter.api.Assertions.assertEquals;\n"
         "\n"
         "import org.junit.jupiter.api.Test;\n"
         "\n"
         "class AppTest {\n"
         "    @Test\n"
         "    void greets() {\n"
         "        assertEquals(\"Hello, World!\", App.greeting(\"World\"));\n"
         "    }\n"
         "}\n"},
        {"README.md", "# " + title(p.name) + "\n\nA Java program, built with " + buildName(p.build) +
                          ". Run App, or run its tests.\n"},
    };
    if (p.build == NewProjectBuild::Maven) {
        files.push_back({"pom.xml",
                         "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                         "<project xmlns=\"http://maven.apache.org/POM/4.0.0\"\n"
                         "         xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"\n"
                         "         xsi:schemaLocation=\"http://maven.apache.org/POM/4.0.0 https://maven.apache.org/xsd/maven-4.0.0.xsd\">\n"
                         "    <modelVersion>4.0.0</modelVersion>\n"
                         "\n"
                         "    <groupId>" + p.package + "</groupId>\n"
                         "    <artifactId>" + p.name + "</artifactId>\n"
                         "    <version>1.0-SNAPSHOT</version>\n"
                         "\n"
                         "    <properties>\n"
                         "        <maven.compiler.release>" + release + "</maven.compiler.release>\n"
                         "        <project.build.sourceEncoding>UTF-8</project.build.sourceEncoding>\n"
                         "    </properties>\n"
                         "\n"
                         "    <dependencyManagement>\n"
                         "        <dependencies>\n"
                         "            <dependency>\n"
                         "                <groupId>org.junit</groupId>\n"
                         "                <artifactId>junit-bom</artifactId>\n"
                         "                <version>" + v::junit + "</version>\n"
                         "                <type>pom</type>\n"
                         "                <scope>import</scope>\n"
                         "            </dependency>\n"
                         "        </dependencies>\n"
                         "    </dependencyManagement>\n"
                         "\n"
                         "    <dependencies>\n"
                         "        <dependency>\n"
                         "            <groupId>org.junit.jupiter</groupId>\n"
                         "            <artifactId>junit-jupiter</artifactId>\n"
                         "            <scope>test</scope>\n"
                         "        </dependency>\n"
                         "    </dependencies>\n"
                         "\n"
                         "    <build>\n"
                         "        <plugins>\n"
                         "            <plugin>\n"
                         "                <groupId>org.apache.maven.plugins</groupId>\n"
                         "                <artifactId>maven-surefire-plugin</artifactId>\n"
                         "                <version>" + v::surefire + "</version>\n"
                         "            </plugin>\n"
                         "        </plugins>\n"
                         "    </build>\n"
                         "</project>\n"});
        files.push_back({".gitignore", "target/\n"});
    } else {
        files.push_back({"settings.gradle.kts", gradleSettings(p)});
        files.push_back({"build.gradle.kts",
                         "plugins {\n"
                         "    application\n"
                         "}\n"
                         "\n"
                         "group = \"" + p.package + "\"\n"
                         "version = \"1.0-SNAPSHOT\"\n"
                         "\n"
                         "repositories {\n"
                         "    mavenCentral()\n"
                         "}\n"
                         "\n"
                         "dependencies {\n"
                         "    testImplementation(platform(\"org.junit:junit-bom:" + std::string(v::junit) + "\"))\n"
                         "    testImplementation(\"org.junit.jupiter:junit-jupiter\")\n"
                         "    testRuntimeOnly(\"org.junit.platform:junit-platform-launcher\")\n"
                         "}\n"
                         "\n"
                         "java {\n"
                         "    sourceCompatibility = JavaVersion.toVersion(" + release + ")\n"
                         "    targetCompatibility = JavaVersion.toVersion(" + release + ")\n"
                         "}\n"
                         "\n"
                         "application {\n"
                         "    mainClass = \"" + p.package + ".App\"\n"
                         "}\n"
                         "\n"
                         "tasks.test {\n"
                         "    useJUnitPlatform()\n"
                         "}\n"});
        files.push_back({".gitignore", "build/\n.gradle/\n.kotlin/\n"});
    }
    return files;
}

std::vector<NewProjectFile> kotlinFiles(const NewProject& p)
{
    const std::string release = std::to_string(p.javaRelease);
    const std::string dir = packagePath(p.package);
    return {
        {"settings.gradle.kts", gradleSettings(p)},
        {"build.gradle.kts",
         "import org.jetbrains.kotlin.gradle.dsl.JvmTarget\n"
         "\n"
         "plugins {\n"
         "    kotlin(\"jvm\") version \"" + std::string(v::kotlin) + "\"\n"
         "    application\n"
         "}\n"
         "\n"
         "group = \"" + p.package + "\"\n"
         "version = \"1.0-SNAPSHOT\"\n"
         "\n"
         "repositories {\n"
         "    mavenCentral()\n"
         "}\n"
         "\n"
         "dependencies {\n"
         "    testImplementation(kotlin(\"test\"))\n"
         "}\n"
         "\n"
         "java {\n"
         "    sourceCompatibility = JavaVersion.toVersion(" + release + ")\n"
         "    targetCompatibility = JavaVersion.toVersion(" + release + ")\n"
         "}\n"
         "\n"
         "kotlin {\n"
         "    compilerOptions {\n"
         "        jvmTarget = JvmTarget.fromTarget(\"" + release + "\")\n"
         "    }\n"
         "}\n"
         "\n"
         "application {\n"
         "    mainClass = \"" + p.package + ".MainKt\"\n"
         "}\n"
         "\n"
         "tasks.test {\n"
         "    useJUnitPlatform()\n"
         "}\n"},
        {"src/main/kotlin/" + dir + "/Main.kt",
         "package " + p.package + "\n"
         "\n"
         "/** \"Hello, <name>!\" */\n"
         "fun greeting(name: String) = \"Hello, $name!\"\n"
         "\n"
         "fun main() {\n"
         "    println(greeting(\"World\"))\n"
         "}\n"},
        {"src/test/kotlin/" + dir + "/MainTest.kt",
         "package " + p.package + "\n"
         "\n"
         "import kotlin.test.Test\n"
         "import kotlin.test.assertEquals\n"
         "\n"
         "class MainTest {\n"
         "    @Test\n"
         "    fun greets() {\n"
         "        assertEquals(\"Hello, World!\", greeting(\"World\"))\n"
         "    }\n"
         "}\n"},
        {".gitignore", "build/\n.gradle/\n.kotlin/\n"},
        {"README.md", "# " + title(p.name) + "\n\nA Kotlin program, built with Gradle. Run main, or run its tests.\n"},
    };
}

} // namespace

std::vector<NewProjectBuild> buildsFor(NewProjectLanguage language)
{
    switch (language) {
    case NewProjectLanguage::Cpp:
        return {NewProjectBuild::CMake};
    case NewProjectLanguage::Java:
        return {NewProjectBuild::Gradle, NewProjectBuild::Maven};
    case NewProjectLanguage::Kotlin:
        return {NewProjectBuild::Gradle};
    }
    return {};
}

const char* languageName(NewProjectLanguage language)
{
    switch (language) {
    case NewProjectLanguage::Cpp:
        return "C++";
    case NewProjectLanguage::Java:
        return "Java";
    case NewProjectLanguage::Kotlin:
        return "Kotlin";
    }
    return "";
}

const char* buildName(NewProjectBuild build)
{
    switch (build) {
    case NewProjectBuild::CMake:
        return "CMake";
    case NewProjectBuild::Gradle:
        return "Gradle";
    case NewProjectBuild::Maven:
        return "Maven";
    }
    return "";
}

std::string checkProjectName(const std::string& name)
{
    if (name.empty())
        return "Give it a name";
    if (name.size() > 64)
        return "That's too long: 64 characters at most";
    if (!std::isalnum(static_cast<unsigned char>(name[0])))
        return "Start it with a letter or a digit";
    if (!std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_' || c == '.'; }))
        return "Use letters, digits, '-', '_' and '.' only";
    if (name.back() == '.')
        return "Don't end it with a '.'";
    return {};
}

std::string checkPackage(const std::string& package)
{
    if (package.empty())
        return "Give it a package, like com.example";
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = package.find('.', start);
        const std::string part = package.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || !(std::isalpha(static_cast<unsigned char>(part[0])) || part[0] == '_') ||
            !std::all_of(part.begin(), part.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
            return "Each part is a name: letters, digits and '_', not starting with a digit (com.example)";
        if (javaKeywords().count(part))
            return "\"" + part + "\" is a keyword, so it can't be part of a package";
        if (dot == std::string::npos)
            return {};
        start = dot + 1;
    }
}

std::string checkNewProject(const NewProject& project)
{
    if (std::string why = checkProjectName(project.name); !why.empty())
        return why;
    const auto builds = buildsFor(project.language);
    if (std::find(builds.begin(), builds.end(), project.build) == builds.end())
        return std::string(languageName(project.language)) + " projects aren't built with " + buildName(project.build);
    if (project.language != NewProjectLanguage::Cpp) {
        if (std::string why = checkPackage(project.package); !why.empty())
            return why;
        if (project.javaRelease < 17)
            return "The project needs Java 17 or newer: JUnit " + std::string(v::junit) + " does";
    }
    if (project.location.empty() || !project.location.is_absolute())
        return "Choose where it goes";
    std::error_code ec;
    if (fs::exists(project.location, ec) && !fs::is_directory(project.location, ec))
        return project.location.string() + " isn't a folder";
    const fs::path folder = project.folder();
    if (fs::exists(folder, ec) && (!fs::is_directory(folder, ec) || !fs::is_empty(folder, ec)))
        return folder.string() + " is there already, and isn't empty";
    return {};
}

std::vector<NewProjectFile> newProjectFiles(const NewProject& project)
{
    switch (project.language) {
    case NewProjectLanguage::Cpp:
        return cppFiles(project);
    case NewProjectLanguage::Java:
        return javaFiles(project);
    case NewProjectLanguage::Kotlin:
        return kotlinFiles(project);
    }
    return {};
}

bool createProject(const NewProject& project, std::string& error, fs::path* mainFile)
{
    error = checkNewProject(project);
    if (!error.empty())
        return false;
    const fs::path folder = project.folder();
    std::error_code ec;
    const bool existed = fs::exists(folder, ec);
    fs::create_directories(folder, ec);
    if (ec) {
        error = "couldn't make " + folder.string() + ": " + ec.message();
        return false;
    }
    for (const NewProjectFile& file : newProjectFiles(project)) {
        const fs::path path = folder / fs::path(file.path);
        fs::create_directories(path.parent_path(), ec);
        if (ec || !writeFileAtomically(path, file.text)) {
            error = "couldn't write " + path.string() + (ec ? ": " + ec.message() : std::string());
            // Nothing half made is left
            if (existed) {
                for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                    fs::remove_all(it->path(), ec);
            } else {
                fs::remove_all(folder, ec);
            }
            return false;
        }
        if (file.executable)
            fs::permissions(path, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                            fs::perm_options::add, ec);
    }
    // Maven looks upward for a .mvn folder, and runs what's in the first one's jvm.config: this one stops it at the
    // project, so nothing in the folders around it is read (Gradle stops at settings.gradle.kts)
    if (project.build == NewProjectBuild::Maven)
        fs::create_directories(folder / ".mvn", ec);
    if (mainFile) {
        const std::string dir = packagePath(project.package);
        switch (project.language) {
        case NewProjectLanguage::Cpp:
            *mainFile = folder / "src/main.cpp";
            break;
        case NewProjectLanguage::Java:
            *mainFile = folder / "src/main/java" / dir / "App.java";
            break;
        case NewProjectLanguage::Kotlin:
            *mainFile = folder / "src/main/kotlin" / dir / "Main.kt";
            break;
        }
    }
    return true;
}

std::vector<std::string> newProjectWrapperCommand(const NewProject& project, const std::string& program)
{
    switch (project.build) {
    case NewProjectBuild::CMake:
        return {};
    case NewProjectBuild::Gradle:
        // The wrapper task is Gradle's own: it reads settings.gradle.kts and build.gradle.kts, nothing more
        return {program, "wrapper", "--gradle-version", v::gradle, "--distribution-type", "bin", "--console=plain"};
    case NewProjectBuild::Maven:
        return {program, "-B", "-ntp", "-q", std::string("org.apache.maven.plugins:maven-wrapper-plugin:") + v::mavenWrapper + ":wrapper",
                std::string("-Dmaven=") + v::maven};
    }
    return {};
}

} // namespace cm
