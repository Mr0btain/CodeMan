#include "CTest.hpp"

#include <nlohmann/json.hpp>

#include <regex>

namespace cm {

namespace fs = std::filesystem;
using Json = nlohmann::json;

CTestList parseCTestJson(std::string_view text)
{
    CTestList list;
    Json json;
    try {
        json = Json::parse(text);
    } catch (const Json::exception& e) {
        list.error = std::string("ctest's test list isn't JSON: ") + e.what();
        return list;
    }
    if (!json.is_object() || json.value("kind", "") != "ctestInfo") {
        list.error = "ctest didn't list its tests";
        return list;
    }
    const Json graph = json.value("backtraceGraph", Json::object());
    const Json files = graph.value("files", Json::array());
    const Json nodes = graph.value("nodes", Json::array());
    for (const Json& t : json.value("tests", Json::array())) {
        if (!t.is_object())
            continue;
        CTestCase c;
        c.name = t.value("name", "");
        for (const Json& arg : t.value("command", Json::array()))
            if (arg.is_string())
                c.command.push_back(arg.get<std::string>());
        for (const Json& p : t.value("properties", Json::array())) {
            const std::string name = p.value("name", "");
            const Json value = p.value("value", Json());
            if (name == "WORKING_DIRECTORY" && value.is_string())
                c.workingDir = value.get<std::string>();
            else if (name == "DISABLED")
                c.disabled = value.is_boolean() ? value.get<bool>() : (value.is_string() && value.get<std::string>() != "OFF");
            else if (name == "LABELS" && value.is_array())
                for (const Json& l : value)
                    if (l.is_string())
                        c.labels.push_back(l.get<std::string>());
        }
        // The backtrace's first node is the add_test call
        if (t.contains("backtrace") && t["backtrace"].is_number_unsigned()) {
            const std::size_t node = t["backtrace"].get<std::size_t>();
            if (node < nodes.size() && nodes[node].is_object()) {
                const std::size_t file = nodes[node].value("file", std::size_t(-1));
                if (file < files.size() && files[file].is_string())
                    c.file = fs::path(files[file].get<std::string>()).lexically_normal();
                c.line = nodes[node].value("line", 0);
            }
        }
        if (!c.name.empty())
            list.tests.push_back(std::move(c));
    }
    list.ok = true;
    return list;
}

std::optional<CTestEvent> CTestOutputParser::line(std::string_view raw)
{
    std::string text(raw);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n'))
        text.pop_back();
    //     Start 3: name
    static const std::regex start(R"(^\s*Start\s+(\d+): (.*)$)");
    // 3/4 Test #2: fail one .........................***Failed    0.00 sec
    // The name may have spaces, and long ones get no dots, so the result is one ctest prints
    static const std::regex result(
        R"(^\s*\d+/\d+ Test\s+#(\d+): (.*?) \.*\s*(\*\*\*)?(Passed|Failed.*?|Skipped|Timeout|Not Run.*?|Exception.*?|Subprocess .*?|Child .*?|Disabled)\s+([\d.]+) sec\s*$)");
    // 2: what test 2 printed
    static const std::regex output(R"(^(\d+): ?(.*)$)");
    std::smatch m;
    if (std::regex_match(text, m, start)) {
        names_[std::stoi(m[1].str())] = m[2].str();
        return CTestEvent{.kind = CTestEvent::Kind::Start, .name = m[2].str(), .status = TestStatus::Running};
    }
    if (std::regex_match(text, m, result)) {
        CTestEvent e{.kind = CTestEvent::Kind::Result, .name = m[2].str()};
        e.detail = m[4].str();
        e.seconds = std::stod(m[5].str());
        if (e.detail == "Passed")
            e.status = TestStatus::Passed;
        else if (e.detail.rfind("Skipped", 0) == 0 || e.detail.rfind("Not Run (Disabled)", 0) == 0)
            e.status = TestStatus::Skipped;
        else
            e.status = TestStatus::Failed; // Failed, Exception, Timeout, Not Run (a missing executable)
        return e;
    }
    if (std::regex_match(text, m, output)) {
        const auto it = names_.find(std::stoi(m[1].str()));
        if (it == names_.end())
            return std::nullopt;
        // ctest's own lines about the test aren't its output
        const std::string body = m[2].str();
        if (body.rfind("Test command: ", 0) == 0 || body.rfind("Working Directory: ", 0) == 0 ||
            body.rfind("Test timeout computed to be: ", 0) == 0 || body.rfind("Environment variables: ", 0) == 0)
            return std::nullopt;
        return CTestEvent{.kind = CTestEvent::Kind::Output, .name = it->second, .text = body};
    }
    return std::nullopt;
}

std::string ctestProgram(const std::string& cmake)
{
    const fs::path path(cmake);
    if (!path.has_parent_path())
        return "ctest";
    fs::path ctest = path.parent_path() / "ctest";
    if (path.has_extension())
        ctest += path.extension();
    std::error_code ec;
    return fs::exists(ctest, ec) ? ctest.string() : "ctest";
}

std::string ctestNameRegex(const std::vector<std::string>& names)
{
    std::string out = "^(";
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i)
            out += '|';
        for (const char c : names[i]) {
            if (std::string_view("^$.|?*+()[]{}\\").find(c) != std::string_view::npos)
                out += '\\';
            out += c;
        }
    }
    return out + ")$";
}

std::vector<std::string> ctestRunCommand(const std::string& ctest, const std::vector<std::string>& names, int jobs,
                                         const std::string& configuration)
{
    std::vector<std::string> command = {ctest, "-V", "--no-tests=error"};
    if (!configuration.empty())
        command.insert(command.end(), {"-C", configuration});
    if (jobs > 1)
        command.insert(command.end(), {"-j", std::to_string(jobs)});
    if (!names.empty())
        command.insert(command.end(), {"-R", ctestNameRegex(names)});
    return command;
}

std::vector<std::string> ctestListCommand(const std::string& ctest, const std::string& configuration)
{
    std::vector<std::string> command = {ctest, "--show-only=json-v1"};
    if (!configuration.empty())
        command.insert(command.end(), {"-C", configuration});
    return command;
}

std::string testGroup(const std::string& name)
{
    // GoogleTest: Suite.Test, or Instance/Suite.Test/0 for parameterized ones
    const std::size_t dot = name.find('.');
    if (dot != std::string::npos && dot > 0 && dot + 1 < name.size() && name.find(' ') == std::string::npos)
        return name.substr(0, dot);
    return {};
}

} // namespace cm
