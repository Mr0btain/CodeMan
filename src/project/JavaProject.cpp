#include "JavaProject.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <regex>
#include <set>

namespace cm {

namespace fs = std::filesystem;

bool isJavaBuildProject(const fs::path& root)
{
    std::error_code ec;
    // Eclipse's own project files too: JDT LS reads them, and they can switch on annotation processors from the project
    for (const char* file : {"pom.xml", "build.gradle", "build.gradle.kts", "settings.gradle", "settings.gradle.kts",
                             ".project", ".classpath", ".factorypath"})
        if (fs::is_regular_file(root / file, ec))
            return true;
    return false;
}

std::string javaPackageOf(std::string_view text)
{
    // Past comments and annotations to the first "package" keyword at the start of a statement
    std::size_t i = 0;
    auto skipSpace = [&] {
        for (;;) {
            while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
                ++i;
            if (text.compare(i, 2, "//") == 0) {
                const std::size_t end = text.find('\n', i);
                i = end == std::string_view::npos ? text.size() : end;
            } else if (text.compare(i, 2, "/*") == 0) {
                const std::size_t end = text.find("*/", i + 2);
                i = end == std::string_view::npos ? text.size() : end + 2;
            } else {
                return;
            }
        }
    };
    for (;;) {
        skipSpace();
        if (i < text.size() && text[i] == '@') {
            // A package annotation: @Name or @Name(...)
            ++i;
            while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' || text[i] == '.'))
                ++i;
            skipSpace();
            if (i < text.size() && text[i] == '(') {
                const std::size_t end = text.find(')', i);
                i = end == std::string_view::npos ? text.size() : end + 1;
            }
            continue;
        }
        break;
    }
    if (text.compare(i, 7, "package") != 0 || i + 7 >= text.size() || !std::isspace(static_cast<unsigned char>(text[i + 7])))
        return {};
    i += 7;
    std::string name;
    for (; i < text.size() && text[i] != ';'; ++i) {
        const char c = text[i];
        if (std::isspace(static_cast<unsigned char>(c)))
            continue;
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.' && c != '$')
            return {};
        name += c;
    }
    return i < text.size() ? name : std::string();
}

std::vector<std::string> javaSourceFolders(const fs::path& root, const std::vector<std::string>& files, std::size_t limit)
{
    std::set<std::string> folders;
    std::size_t read = 0;
    for (const std::string& file : files) {
        if (file.size() < 6 || file.compare(file.size() - 5, 5, ".java") != 0)
            continue;
        const std::size_t slash = file.rfind('/');
        const std::string folder = slash == std::string::npos ? std::string() : file.substr(0, slash);
        // A folder already known to be a source folder's package folder needs no read: most files share one
        bool known = false;
        for (const std::string& f : folders)
            if (folder == f || (folder.size() > f.size() && folder.compare(0, f.size(), f) == 0 && (f.empty() || folder[f.size()] == '/'))) {
                known = true;
                break;
            }
        if (known || read >= limit)
            continue;
        ++read;
        std::ifstream in(root / fs::path(file), std::ios::binary);
        std::string head(4096, '\0');
        in.read(head.data(), std::streamsize(head.size()));
        head.resize(std::size_t(in.gcount()));
        std::string package = javaPackageOf(head);
        std::replace(package.begin(), package.end(), '.', '/');
        std::string source = folder;
        if (!package.empty()) {
            if (folder == package)
                source.clear();
            else if (folder.size() > package.size() && folder.compare(folder.size() - package.size(), package.size(), package) == 0 &&
                     folder[folder.size() - package.size() - 1] == '/')
                source = folder.substr(0, folder.size() - package.size() - 1);
        }
        folders.insert(source.empty() ? "." : source);
    }
    // "." matched everything above; it stays only as itself
    return {folders.begin(), folders.end()};
}

} // namespace cm

namespace cm {

namespace {

std::string readText(const fs::path& path, std::size_t limit = 1u << 20)
{
    std::ifstream in(path, std::ios::binary);
    std::string text(limit, '\0');
    in.read(text.data(), std::streamsize(limit));
    text.resize(std::size_t(in.gcount()));
    return text;
}

/** [text] without // and block comments (Groovy, Kotlin and XML's <!-- -->) */
std::string withoutComments(std::string_view text, bool xml)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (xml && text.compare(i, 4, "<!--") == 0) {
            const std::size_t end = text.find("-->", i + 4);
            i = end == std::string_view::npos ? text.size() : end + 3;
        } else if (!xml && text.compare(i, 2, "//") == 0) {
            const std::size_t end = text.find('\n', i);
            i = end == std::string_view::npos ? text.size() : end;
        } else if (!xml && text.compare(i, 2, "/*") == 0) {
            const std::size_t end = text.find("*/", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 2;
        } else if (!xml && (text[i] == '"' || text[i] == '\'')) {
            // Strings stay whole, so a "//" in one isn't a comment
            const char quote = text[i];
            std::size_t j = i + 1;
            while (j < text.size() && text[j] != quote && text[j] != '\n')
                j += text[j] == '\\' ? 2 : 1;
            out.append(text.substr(i, std::min(j + 1, text.size()) - i));
            i = j + 1;
        } else {
            out += text[i++];
        }
    }
    return out;
}

/** The quoted strings in [text], in order */
std::vector<std::string> quotedStrings(std::string_view text)
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '"' && text[i] != '\'')
            continue;
        const char quote = text[i];
        const std::size_t end = text.find(quote, i + 1);
        if (end == std::string_view::npos)
            break;
        out.emplace_back(text.substr(i + 1, end - i - 1));
        i = end;
    }
    return out;
}

std::string trim(std::string_view s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return std::string(s.substr(a, b - a));
}

/** "1.8" -> 8, "17" -> 17, "JavaVersion.VERSION_11" -> 11, "VERSION_1_8" -> 8 */
int releaseNumber(std::string text)
{
    for (char& c : text)
        if (c == '_')
            c = '.';
    std::size_t i = text.find_first_of("0123456789");
    if (i == std::string::npos)
        return 0;
    int n = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])))
        n = n * 10 + (text[i++] - '0');
    if (n == 1 && i + 1 < text.size() && text[i] == '.' && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
        n = 0;
        for (++i; i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])); ++i)
            n = n * 10 + (text[i] - '0');
    }
    return n;
}

} // namespace

std::string JavaBuild::name() const
{
    return kind == JavaBuildKind::Gradle ? "Gradle" : kind == JavaBuildKind::Maven ? "Maven" : "";
}

std::vector<JavaModule> parseGradleSettings(std::string_view raw, const fs::path& root)
{
    const std::string text = withoutComments(raw, false);
    std::vector<JavaModule> modules;
    std::map<std::string, fs::path> folders;
    // project(':x').projectDir = file('elsewhere/x')
    for (std::size_t at = text.find("project("); at != std::string::npos; at = text.find("project(", at + 8)) {
        const std::size_t close = text.find(')', at);
        const std::size_t dir = text.find("projectDir", at);
        const std::size_t lineEnd = text.find('\n', at);
        if (close == std::string::npos || dir == std::string::npos || dir > lineEnd)
            continue;
        const std::vector<std::string> names = quotedStrings(text.substr(at, close - at));
        const std::vector<std::string> paths = quotedStrings(text.substr(dir, lineEnd == std::string::npos ? std::string::npos : lineEnd - dir));
        if (!names.empty() && !paths.empty()) {
            std::string name = names[0];
            if (!name.empty() && name[0] == ':')
                name.erase(0, 1);
            folders[name] = root / fs::path(paths[0]);
        }
    }
    for (std::size_t at = text.find("include"); at != std::string::npos; at = text.find("include", at + 7)) {
        // A word of its own: include(...) or include '...'; not includeBuild or includeFlat
        if (at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_' || text[at - 1] == '.'))
            continue;
        std::size_t i = at + 7;
        if (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_'))
            continue;
        // To the end of the statement: a closing parenthesis, or the line
        std::size_t end;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
            ++i;
        if (i < text.size() && text[i] == '(')
            end = text.find(')', i);
        else
            end = text.find('\n', i);
        if (end == std::string::npos)
            end = text.size();
        const std::vector<std::string> names = quotedStrings(std::string_view(text).substr(i, end - i));
        for (std::string name : names) {
            if (!name.empty() && name[0] == ':')
                name.erase(0, 1);
            if (name.empty())
                continue;
            fs::path folder = root;
            if (const auto f = folders.find(name); f != folders.end()) {
                folder = f->second;
            } else {
                std::string path = name;
                std::replace(path.begin(), path.end(), ':', '/');
                folder = root / fs::path(path);
            }
            modules.push_back({name, folder.lexically_normal()});
        }
    }
    return modules;
}

std::vector<JavaModule> parsePomModules(std::string_view raw, const fs::path& root)
{
    const std::string text = withoutComments(raw, true);
    std::vector<JavaModule> modules;
    const std::size_t open = text.find("<modules>");
    const std::size_t close = text.find("</modules>", open);
    if (open == std::string::npos || close == std::string::npos)
        return modules;
    for (std::size_t at = text.find("<module>", open); at != std::string::npos && at < close;
         at = text.find("<module>", at + 8)) {
        const std::size_t end = text.find("</module>", at);
        if (end == std::string::npos || end > close)
            break;
        const std::string name = trim(text.substr(at + 8, end - at - 8));
        if (!name.empty())
            modules.push_back({name, (root / fs::path(name)).lexically_normal()});
    }
    return modules;
}

int parseJavaRelease(std::string_view raw, bool maven)
{
    const std::string text = withoutComments(raw, maven);
    if (maven) {
        for (const char* tag : {"maven.compiler.release", "release", "maven.compiler.source", "maven.compiler.target",
                                "java.version", "source"}) {
            const std::string open = std::string("<") + tag + ">";
            const std::size_t at = text.find(open);
            if (at == std::string::npos)
                continue;
            const std::size_t end = text.find('<', at + open.size());
            const std::string value = trim(text.substr(at + open.size(), end - at - open.size()));
            if (value.find("${") != std::string::npos)
                continue; // a property: its value is found by its own tag
            if (const int n = releaseNumber(value))
                return n;
        }
        return 0;
    }
    // languageVersion.set(JavaLanguageVersion.of(21)), languageVersion = JavaLanguageVersion.of(17)
    if (const std::size_t at = text.find("JavaLanguageVersion.of("); at != std::string::npos)
        if (const int n = releaseNumber(text.substr(at + 23, 8)))
            return n;
    for (const char* key : {"sourceCompatibility", "jvmToolchain(", "targetCompatibility"}) {
        const std::size_t at = text.find(key);
        if (at == std::string::npos)
            continue;
        const std::size_t end = text.find('\n', at);
        if (const int n = releaseNumber(text.substr(at, end == std::string::npos ? std::string::npos : end - at)))
            return n;
    }
    return 0;
}

JavaBuild detectJavaBuild(const fs::path& root)
{
    JavaBuild build;
    build.root = root;
    std::error_code ec;
    auto has = [&](const char* name) { return fs::is_regular_file(root / name, ec); };
#ifdef _WIN32
    const char* gradlew = "gradlew.bat";
    const char* mvnw = "mvnw.cmd";
#else
    const char* gradlew = "gradlew";
    const char* mvnw = "mvnw";
#endif
    if (has("settings.gradle") || has("settings.gradle.kts") || has("build.gradle") || has("build.gradle.kts")) {
        build.kind = JavaBuildKind::Gradle;
        if (has(gradlew))
            build.wrapper = root / gradlew;
        for (const char* settings : {"settings.gradle.kts", "settings.gradle"})
            if (has(settings)) {
                build.modules = parseGradleSettings(readText(root / settings), root);
                break;
            }
        // The root's build file, then each module's, until one says
        std::vector<fs::path> files = {root / "build.gradle.kts", root / "build.gradle"};
        for (const JavaModule& m : build.modules) {
            files.push_back(m.folder / "build.gradle.kts");
            files.push_back(m.folder / "build.gradle");
        }
        for (const fs::path& f : files)
            if (fs::is_regular_file(f, ec))
                if ((build.javaRelease = parseJavaRelease(readText(f), false)))
                    break;
    } else if (has("pom.xml")) {
        build.kind = JavaBuildKind::Maven;
        if (has(mvnw))
            build.wrapper = root / mvnw;
        const std::string pom = readText(root / "pom.xml");
        build.modules = parsePomModules(pom, root);
        build.javaRelease = parseJavaRelease(pom, true);
    }
    return build;
}

std::vector<GradleTask> parseGradleTasks(std::string_view output)
{
    std::vector<GradleTask> tasks;
    std::vector<std::string> lines;
    for (std::size_t pos = 0; pos <= output.size();) {
        std::size_t end = output.find('\n', pos);
        if (end == std::string_view::npos)
            end = output.size();
        std::string line(output.substr(pos, end - pos));
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(std::move(line));
        pos = end + 1;
    }
    auto dashes = [](const std::string& s) { return !s.empty() && s.find_first_not_of('-') == std::string::npos; };
    std::string group;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        // A group: its name over a row of dashes ("Build tasks" / "-----------")
        if (i + 1 < lines.size() && dashes(lines[i + 1]) && !line.empty() && !dashes(line)) {
            group = line.rfind("Tasks runnable from", 0) == 0 ? std::string() : line;
            ++i;
            continue;
        }
        if (line.empty() || group.empty()) {
            if (line.empty())
                continue;
            if (group.empty())
                continue;
        }
        if (line.rfind("To see ", 0) == 0 || line.rfind("BUILD ", 0) == 0 || line.rfind("> Task", 0) == 0 ||
            line.rfind("Pattern: ", 0) == 0) {
            group.clear();
            continue;
        }
        // "name - description", or a name on its own; names have no spaces
        const std::size_t sep = line.find(" - ");
        std::string name = trim(sep == std::string::npos ? line : line.substr(0, sep));
        if (name.empty() || name.find(' ') != std::string::npos)
            continue;
        tasks.push_back({name, group, sep == std::string::npos ? std::string() : trim(line.substr(sep + 3))});
    }
    return tasks;
}

const std::vector<std::string>& mavenPhases()
{
    static const std::vector<std::string> phases = {"clean", "validate", "compile", "test", "package", "verify", "install"};
    return phases;
}

std::vector<std::string> javaBuildCommand(const JavaBuild& build, const std::string& program,
                                          const std::vector<std::string>& goals, const std::string& module)
{
    std::vector<std::string> command = {program};
    if (build.kind == JavaBuildKind::Gradle) {
        command.push_back("--console=plain");
        bool option = false;
        for (const std::string& goal : goals) {
            // Options and their values ("--tests" "a.B") stay as they are; tasks go in the module
            if (module.empty() || goal.find(':') != std::string::npos || (!goal.empty() && goal[0] == '-') || option)
                command.push_back(goal);
            else
                command.push_back(":" + module + ":" + goal);
            option = goal == "--tests";
        }
    } else {
        // Batch mode: no prompts, no colors; no download progress
        command.insert(command.end(), {"-B", "-ntp"});
        command.insert(command.end(), goals.begin(), goals.end());
        if (!module.empty())
            command.insert(command.end(), {"-pl", module, "-am"});
    }
    return command;
}

std::string kotlinMainClass(std::string_view text, const fs::path& file)
{
    static const std::regex packageLine(R"(^\s*package\s+([A-Za-z_][\w.`]*)\s*;?\s*$)");
    static const std::regex jvmName(R"re(^\s*@file\s*:\s*JvmName\s*\(\s*"([^"]+)"\s*\))re");
    // At the start of a line (top-level), after modifiers; the parameter list is checked below
    static const std::regex mainLine(R"(^(?:(?:public|internal|suspend|inline)\s+)*fun\s+main\s*\(([^)]*)\))");
    std::string package, name;
    bool found = false, comment = false;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos)
            end = text.size();
        std::string line(text.substr(pos, end - pos));
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // Block comments, roughly: a line that opens one without closing it starts one
        if (comment) {
            if (line.find("*/") != std::string::npos)
                comment = false;
            continue;
        }
        const std::size_t open = line.find("/*");
        if (open != std::string::npos && line.find("*/", open) == std::string::npos) {
            comment = true;
            line.erase(open);
        }
        std::smatch m;
        if (package.empty() && std::regex_search(line, m, packageLine)) {
            package = m[1].str();
            std::erase(package, '`');
        } else if (name.empty() && std::regex_search(line, m, jvmName)) {
            name = m[1].str();
        } else if (!found && std::regex_search(line, m, mainLine)) {
            std::string params = m[1].str();
            params.erase(std::remove_if(params.begin(), params.end(), [](unsigned char c) { return std::isspace(c); }), params.end());
            found = params.empty() || params.ends_with(":Array<String>") || params.ends_with(":Array<outString>") ||
                    (params.starts_with("vararg") && params.ends_with(":String"));
        }
    }
    if (!found)
        return {};
    if (name.empty()) {
        // The file facade: the file's name, capitalized, with Kt after it; characters a name can't have become _
        name = file.stem().string();
        for (char& c : name)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '$')
                c = '_';
        if (name.empty())
            return {};
        name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
        name += "Kt";
    }
    return package.empty() ? name : package + "." + name;
}

bool hasKotlinSources(const std::vector<std::string>& files)
{
    return std::any_of(files.begin(), files.end(), [](const std::string& f) {
        return f.ends_with(".kt") && !f.starts_with("build/") && f.find("/build/") == std::string::npos;
    });
}

std::string_view gradleKotlinClassesScript()
{
    return R"(// Written by CodeMan for JDT LS: the classes the Kotlin compiler writes go on the Eclipse classpath that JDT LS
// imports, so Java code that uses Kotlin classes resolves once they're compiled. It changes nothing else.
allprojects { p ->
    p.plugins.withId("org.jetbrains.kotlin.jvm") {
        p.apply plugin: "eclipse"
        p.eclipse.classpath.file.whenMerged { cp ->
            p.sourceSets.each { set ->
                def dir = p.layout.buildDirectory.dir("classes/kotlin/" + set.name).get().asFile
                def lib = new org.gradle.plugins.ide.eclipse.model.Library(cp.fileReference(dir))
                if (set.name.toLowerCase().contains("test"))
                    lib.entryAttributes.put("test", "true")
                cp.entries.add(lib)
            }
        }
    }
}
)";
}

} // namespace cm
