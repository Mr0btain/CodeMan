// CodeMan's Phase 0 spike: the editor element on the kit, tree-sitter highlighting, and clangd diagnostics.
//
//   codeman-spike                          a generated 1,000,000 line C++ file
//   codeman-spike --file path.cpp          a file of yours
//   codeman-spike --lines 200000           a generated file of that many lines
//   codeman-spike --lsp                    spike/sample/main.cpp with clangd's diagnostics (--clangd <path> to pick one)
//   codeman-spike --bench                  scroll and typing timings on the generated file, then exit
//   codeman-spike --selftest [dir]         drive the editor with real SDL events, check the results, exit 0 if all pass
//   codeman-spike --screenshot out.png     draw a few frames, save the last one, exit
//   --palette <id> --light                 the kit's theme options

#include "core/Process.hpp"
#include "lsp/LspClient.hpp"
#include "syntax/Syntax.hpp"
#include "ui/EditorElement.hpp"

#include <tmui/tmui.hpp>

#include <RmlUi/Core.h>
#include <RmlUi/Debugger.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

TMUI_DECLARE_RESOURCES(spike)

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

struct Options {
    tmui::ThemeSettings theme;
    std::string file;
    std::size_t lines = 1'000'000;
    bool lsp = false;
    std::string clangd;
    bool bench = false;
    bool selftest = false;
    std::string selftestDir;
    std::string screenshot;
};

Options parseArgs(int argc, char** argv)
{
    Options options;
    options.theme.font = "barlow";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        const bool nextIsValue = hasValue && argv[i + 1][0] != '-';
        if (arg == "--file" && hasValue)
            options.file = argv[++i];
        else if (arg == "--lines" && hasValue)
            options.lines = std::stoul(argv[++i]);
        else if (arg == "--lsp")
            options.lsp = true;
        else if (arg == "--clangd" && hasValue)
            options.clangd = argv[++i];
        else if (arg == "--bench")
            options.bench = true;
        else if (arg == "--selftest") {
            options.selftest = true;
            if (nextIsValue)
                options.selftestDir = argv[++i];
        } else if (arg == "--screenshot" && hasValue)
            options.screenshot = argv[++i];
        else if (arg == "--palette" && hasValue)
            options.theme.palette = argv[++i];
        else if (arg == "--light")
            options.theme.dark = false;
    }
    return options;
}

/** A C++ file of [lines] lines that looks like real code, so highlighting has every kind of token to do */
std::string generateSource(std::size_t lines)
{
    static const char* block[] = {
        "// Section %zu: generated for the spike",
        "#include <vector>",
        "namespace bench_%zu {",
        "",
        "struct Ticket%zu {",
        "    int number = %zu;",
        "    double price = 12.5 * %zu;",
        "    const char* title = \"Brake pads, front axle\";",
        "};",
        "",
        "/* Adds up the tickets",
        "   in one bay */",
        "template <typename T>",
        "static int total_%zu(const std::vector<T>& items, bool strict)",
        "{",
        "\tint sum = 0; // tabs indent this line",
        "    for (const auto& item : items) {",
        "        if (strict && item.number < 0)",
        "            return -1;",
        "        sum += item.number + 0x%zx;",
        "    }",
        "    return sum;",
        "}",
        "",
        "} // namespace bench_%zu",
    };
    constexpr std::size_t blockLines = std::size(block);
    std::string out;
    out.reserve(lines * 32);
    char line[256];
    for (std::size_t i = 0; i < lines; ++i) {
        const std::size_t section = i / blockLines;
        std::snprintf(line, sizeof line, block[i % blockLines], section);
        out += line;
        if (i + 1 < lines)
            out += '\n';
    }
    return out;
}

std::string readFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

struct Summary {
    double mean = 0, p50 = 0, p99 = 0, max = 0;
};

Summary summarize(std::vector<double> samples)
{
    Summary s;
    if (samples.empty())
        return s;
    std::sort(samples.begin(), samples.end());
    s.mean = std::accumulate(samples.begin(), samples.end(), 0.0) / double(samples.size());
    s.p50 = samples[samples.size() / 2];
    s.p99 = samples[std::min(samples.size() - 1, samples.size() * 99 / 100)];
    s.max = samples.back();
    return s;
}

void printSummary(const char* name, const std::vector<double>& samples)
{
    const Summary s = summarize(samples);
    std::printf("%-28s n=%-5zu mean %6.2f ms   p50 %6.2f   p99 %6.2f   max %6.2f\n", name, samples.size(), s.mean, s.p50,
                s.p99, s.max);
}

/** The spike's window: the editor, its status bar and optional language server */
class Spike {
public:
    Spike(tmui::App& app, Rml::ElementDocument* document, cm::EditorElement* editor)
        : app_(app), document_(document), editor_(editor)
    {
        editor_->setColors(app_.theme().colors());
        editor_->onChange([this] { changed_ = true; });
    }

    ~Spike()
    {
        if (lsp_)
            lsp_->shutdown();
    }

    void open(std::string text, const std::string& name, bool background)
    {
        editor_->setSyntax(nullptr);
        editor_->setText(std::move(text));
        set("file", name + "  ·  " + std::to_string(editor_->buffer().lineCount()) + " lines");
        auto syntax = cm::Syntax::create(cm::cppLanguage());
        if (!syntax)
            return;
        if (background) {
            // Show the text at once; colors come when the worker's parse is in
            parseStart_ = Clock::now();
            firstParseMs_ = 0;
            syntax->startBackground(editor_->buffer(), [this](std::function<void()> task) { app_.post(std::move(task)); },
                                    [this] {
                                        if (firstParseMs_ == 0)
                                            firstParseMs_ = editor_->syntax()->lastParseMs();
                                        ++treesInstalled_;
                                        editor_->invalidateLines();
                                        app_.requestRedraw();
                                    });
        } else {
            syntax->parse(editor_->buffer());
            firstParseMs_ = syntax->lastParseMs();
        }
        editor_->setSyntax(std::move(syntax));
    }

    bool startLanguageServer(const std::string& path, std::string clangd)
    {
        if (clangd.empty())
            for (const char* name : {"clangd", "clangd-22", "clangd-21", "clangd-20", "clangd-19", "clangd-18"})
                if (!cm::findOnPath(name).empty()) {
                    clangd = name;
                    break;
                }
        if (clangd.empty()) {
            setBadge("clangd not found", "danger");
            return false;
        }
        const std::string root = fs::path(path).parent_path().string();
        lsp_ = cm::LspClient::start({{clangd, "--log=error", "--background-index=false"}, root});
        if (!lsp_) {
            setBadge("clangd didn't start", "danger");
            return false;
        }
        uri_ = cm::LspClient::fileUri(path);
        setBadge("clangd starting", "neutral");
        lsp_->onReady([this](const std::string& encoding) {
            app_.post([this, encoding] {
                utf8_ = encoding == "utf-8";
                lsp_->didOpen(uri_, "cpp", editor_->buffer().text());
                setBadge("clangd · " + encoding, "accent");
            });
        });
        lsp_->onDiagnostics([this](const std::string& uri, std::vector<cm::Diagnostic> diagnostics) {
            if (uri != uri_)
                return;
            app_.post([this, diagnostics = std::move(diagnostics)]() mutable {
                ++diagnosticsReceived_;
                editor_->setDiagnostics(std::move(diagnostics), utf8_);
                const auto& all = editor_->diagnostics();
                const auto errors = std::count_if(all.begin(), all.end(), [](const cm::Diagnostic& d) { return d.severity == 1; });
                const std::size_t others = all.size() - std::size_t(errors);
                setBadge(std::to_string(errors) + (errors == 1 ? " error, " : " errors, ") + std::to_string(others) +
                             (others == 1 ? " warning or note" : " warnings or notes"),
                         errors ? "danger" : "success");
                app_.requestRedraw();
            });
        });
        return true;
    }

    /** After each frame: send changes to the server, and refresh the status bar */
    void afterFrame()
    {
        if (changed_ && lsp_ && lsp_->ready()) {
            lsp_->didChange(uri_, editor_->buffer().text());
        }
        changed_ = false;

        const std::size_t line = editor_->caretLine();
        set("status-caret", "Ln " + std::to_string(line + 1) + ", Col " + std::to_string(editor_->caretColumn()));
        std::string message;
        for (const cm::Diagnostic& d : editor_->diagnostics())
            if (std::size_t(d.start.line) == line) {
                message = d.message;
                break;
            }
        set("status-diagnostic", message);

        char timing[200];
        const cm::EditorStats& stats = editor_->stats();
        cm::Syntax* syntax = editor_->syntax();
        std::snprintf(timing, sizeof timing, "%s  ·  parse %.1f ms  ·  render %.2f ms (%d lines built)  ·  %s",
                      syntax && syntax->parsing() ? "parsing…" : "parsed", syntax ? syntax->lastParseMs() : 0.0,
                      stats.lastRenderMs, stats.linesBuilt, app_.window().rendererName());
        set("status-timing", timing);
    }

    cm::EditorElement* editor() const { return editor_; }
    cm::LspClient* lsp() const { return lsp_.get(); }
    int diagnosticsReceived() const { return diagnosticsReceived_; }
    double firstParseMs() const { return firstParseMs_; }
    int treesInstalled() const { return treesInstalled_; }
    bool parsed() const { return editor_->syntax() && !editor_->syntax()->parsing(); }

private:
    void set(const char* id, const std::string& text)
    {
        if (Rml::Element* element = document_->GetElementById(id))
            if (element->GetInnerRML() != tmui::escapeRml(text))
                element->SetInnerRML(tmui::escapeRml(text));
    }

    void setBadge(const std::string& text, const char* tone)
    {
        Rml::Element* badge = document_->GetElementById("lsp-badge");
        badge->SetAttribute("tone", tone);
        badge->SetInnerRML(tmui::escapeRml(text));
    }

    tmui::App& app_;
    Rml::ElementDocument* document_;
    cm::EditorElement* editor_;
    std::unique_ptr<cm::LspClient> lsp_;
    std::string uri_;
    bool utf8_ = true;
    bool changed_ = false;
    int diagnosticsReceived_ = 0;
    double firstParseMs_ = 0;
    int treesInstalled_ = 0;
    Clock::time_point parseStart_{};
};

// --- Self-test: real SDL events through the kit's window, then checks on the editor ---

class SelfTest {
public:
    SelfTest(tmui::App& app, Spike& spike, std::string dir) : app_(app), spike_(spike), dir_(std::move(dir)) {}

    int run()
    {
        cm::EditorElement* editor = spike_.editor();
        spike_.open("int main() {\n    return 0;\n}\n", "selftest.cpp", false);
        frames(3);

        // Click at the start of line 2's text
        clickAt(editor, 1, 4);
        frames(2);
        check("A click focuses the editor", editor->IsPseudoClassSet("focus"));
        check("A click puts the caret on the line clicked", editor->caretLine() == 1 && editor->caretColumn() == 5);

        text("x");
        frames(1);
        check("Typing inserts text", editor->buffer().lineText(1) == "    xreturn 0;");

        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
        frames(1);
        check("Ctrl+Z undoes it", editor->buffer().lineText(1) == "    return 0;");

        withModifier(SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, [&] { key(SDLK_Z); });
        frames(1);
        check("Ctrl+Shift+Z redoes it", editor->buffer().lineText(1) == "    xreturn 0;");
        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
        frames(1);

        key(SDLK_TAB);
        frames(1);
        check("Tab indents instead of moving focus",
              editor->IsPseudoClassSet("focus") && editor->buffer().lineText(1) == "        return 0;");
        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
        frames(1);

        key(SDLK_END);
        key(SDLK_RETURN);
        frames(1);
        check("Enter keeps the indentation", editor->buffer().lineText(2) == "    " && editor->caretLine() == 2);
        withModifier(SDL_KMOD_LCTRL, [&] { key(SDLK_Z); });
        frames(1);

        key(SDLK_UP);
        frames(1);
        check("Up moves to the line above", editor->caretLine() == 0);
        withModifier(SDL_KMOD_LSHIFT, [&] { key(SDLK_HOME); });
        frames(1);
        check("Shift+Home selects to the line start", editor->anchor() == 12 && editor->caret() == 0);
        key(SDLK_DOWN);
        key(SDLK_END);
        frames(1);
        snap("editing.png");

        // IME: a composition shows inline, then the commit replaces it
        editing("ni", 2);
        frames(2);
        const auto [start, end] = editor->composition();
        check("IME composition shows inline", editor->buffer().lineText(1) == "    return 0;ni" && end - start == 2);
        if (end - start != 2 || editor->buffer().lineText(1) != "    return 0;ni")
            std::printf("       line 2 is \"%s\", composition %d..%d\n", editor->buffer().lineText(1).c_str(), start, end);
        snap("ime-composing.png");
        editing("", 0);
        text("你");
        frames(2);
        check("IME commit replaces the composition",
              editor->buffer().lineText(1) == "    return 0;你" && editor->composition().first == editor->composition().second);

        // Highlighting: "return" is a keyword, "0" a number
        const auto& kinds = editor->syntax()->kinds();
        const auto spans = editor->syntax()->highlights(editor->buffer(), 0, editor->buffer().length());
        auto kindAt = [&](std::size_t offset) {
            std::string found;
            for (const cm::HighlightSpan& span : spans)
                if (span.start <= offset && offset < span.end)
                    found = kinds[span.kind];
            return found;
        };
        const std::size_t returnAt = editor->buffer().lineStart(1) + 4;
        check("tree-sitter: return is a keyword", kindAt(returnAt).rfind("keyword", 0) == 0);
        check("tree-sitter: 0 is a number", kindAt(returnAt + 7) == "number");
        check("tree-sitter: int is a type", kindAt(0).rfind("type", 0) == 0);

        // Mouse wheel scrolls a long file, without moving the caret
        spike_.open(generateSource(5000), "scroll.cpp", false);
        frames(2);
        mouseMoveTo(editor, 10, 3);
        wheel(-10);
        frames(3);
        check("The wheel scrolls", editor->scrollY() > editor->lineHeight() * 20);
        snap("scrolled.png");

        std::printf("\n%d of %d checks passed\n", passed_, total_);
        return passed_ == total_ ? 0 : 1;
    }

private:
    void check(const char* name, bool ok)
    {
        ++total_;
        passed_ += ok ? 1 : 0;
        std::printf("[%s] %s\n", ok ? "pass" : "FAIL", name);
    }

    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
            app_.frame({.wait = false, .forceRender = true});
        spike_.afterFrame();
    }

    void snap(const char* name)
    {
        if (dir_.empty())
            return;
        const std::string path = (fs::path(dir_) / name).string();
        app_.frame({.wait = false, .forceRender = true, .screenshot = path});
    }

    SDL_Window* window() const { return app_.window().sdlWindow(); }
    float density() const
    {
        const float d = SDL_GetWindowPixelDensity(window());
        return d > 0 ? d : 1.f;
    }

    void push(SDL_Event event) { SDL_PushEvent(&event); }

    /** Window coordinates (SDL's, not pixels) of a line and column in the editor */
    SDL_FPoint pointOf(cm::EditorElement* editor, std::size_t line, std::size_t column)
    {
        const Rml::Vector2f origin = editor->GetAbsoluteOffset(Rml::BoxArea::Padding);
        // The gutter is (digits + 3) cells; read the cell from the font the editor uses
        const float cell = editor->GetLineHeight() > 0 ? cellWidth(editor) : 8.f;
        std::size_t digits = 3;
        for (std::size_t n = editor->buffer().lineCount(), d = 1; n >= 10; n /= 10)
            digits = std::max(digits, ++d);
        const float x = origin.x + float(digits + 3) * cell + (float(column) + 0.2f) * cell;
        const float y = origin.y + (float(line) + 0.5f) * editor->lineHeight() - editor->scrollY();
        return {x / density(), y / density()};
    }

    float cellWidth(cm::EditorElement* editor)
    {
        static const Rml::String language;
        return float(Rml::GetFontEngineInterface()->GetStringWidth(editor->GetFontFaceHandle(), Rml::String(100, 'M'),
                                                                   Rml::TextShapingContext{language})) / 100.f;
    }

    void mouseMoveTo(cm::EditorElement* editor, std::size_t line, std::size_t column)
    {
        const SDL_FPoint at = pointOf(editor, line, column);
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(window());
        event.motion.x = at.x;
        event.motion.y = at.y;
        push(event);
    }

    void clickAt(cm::EditorElement* editor, std::size_t line, std::size_t column)
    {
        mouseMoveTo(editor, line, column);
        for (bool down : {true, false}) {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.windowID = SDL_GetWindowID(window());
            event.button.button = SDL_BUTTON_LEFT;
            event.button.down = down;
            event.button.clicks = 1;
            const SDL_FPoint at = pointOf(editor, line, column);
            event.button.x = at.x;
            event.button.y = at.y;
            push(event);
        }
    }

    void wheel(float y)
    {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_WHEEL;
        event.wheel.windowID = SDL_GetWindowID(window());
        event.wheel.y = y;
        push(event);
    }

    void key(SDL_Keycode code)
    {
        for (bool down : {true, false}) {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.windowID = SDL_GetWindowID(window());
            event.key.key = code;
            event.key.mod = SDL_GetModState();
            event.key.down = down;
            push(event);
        }
        // RmlUi's SDL code reads modifiers from SDL_GetModState when it handles the event, so handle it now
        frames(1);
    }

    void withModifier(SDL_Keymod mod, const std::function<void()>& action)
    {
        SDL_SetModState(mod);
        action();
        SDL_SetModState(SDL_KMOD_NONE);
    }

    void text(const char* utf8)
    {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = SDL_GetWindowID(window());
        event.text.text = utf8; // literals only: they outlive the event
        push(event);
    }

    void editing(const char* utf8, int cursor)
    {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_EDITING;
        event.edit.windowID = SDL_GetWindowID(window());
        event.edit.text = utf8;
        event.edit.start = cursor;
        event.edit.length = 0;
        push(event);
    }

    tmui::App& app_;
    Spike& spike_;
    std::string dir_;
    int passed_ = 0, total_ = 0;
};

// --- Benchmark ---

int bench(tmui::App& app, Spike& spike, std::size_t lines)
{
    cm::EditorElement* editor = spike.editor();
    const auto generateStart = Clock::now();
    std::string source = generateSource(lines);
    const double generateMs = std::chrono::duration<double, std::milli>(Clock::now() - generateStart).count();
    const std::size_t bytes = source.size();

    const auto openStart = Clock::now();
    spike.open(std::move(source), "generated.cpp", true);
    app.frame({.wait = false, .forceRender = true});
    const double firstFrameMs = std::chrono::duration<double, std::milli>(Clock::now() - openStart).count();

    // Wait for the background parse
    const auto parseWait = Clock::now();
    while (!spike.parsed() && Clock::now() - parseWait < std::chrono::seconds(120))
        app.frame({.wait = true});
    std::printf("file: %zu lines, %.1f MB (generated in %.0f ms)\n", lines, double(bytes) / 1e6, generateMs);
    std::printf("open to first frame (text shown, parse running): %.1f ms\n", firstFrameMs);
    std::printf("initial tree-sitter parse (worker thread, colors appear after it): %.0f ms\n", spike.firstParseMs());

    auto timedFrame = [&] {
        const auto start = Clock::now();
        app.frame({.wait = false, .forceRender = true});
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };

    // Smooth scrolling: 600 frames, 3 lines per frame
    std::vector<double> scroll, render;
    for (int i = 0; i < 600; ++i) {
        editor->scrollBy(editor->lineHeight() * 3);
        scroll.push_back(timedFrame());
        render.push_back(editor->stats().lastRenderMs);
    }
    printSummary("scroll frame", scroll);
    printSummary("  of which editor OnRender", render);

    // Jumps: every frame somewhere new in the file, nothing cached
    std::vector<double> jumps;
    for (int i = 0; i < 200; ++i) {
        editor->scrollTo(float((i * 7919) % lines) * editor->lineHeight());
        jumps.push_back(timedFrame());
    }
    printSummary("jump frame (cold lines)", jumps);

    // Typing in the middle of the file: one character per frame, timed from the input to the frame done. The
    // reparse runs on the worker meanwhile; colors catch up when it lands
    editor->Focus(true);
    editor->setCaret(editor->buffer().lineEnd(lines / 2));
    app.frame({.wait = false, .forceRender = true});
    std::vector<double> typing;
    const int treesBefore = spike.treesInstalled();
    const char* word = "sum += 1;";
    const auto typingStart = Clock::now();
    for (int i = 0; i < 300; ++i) {
        const auto start = Clock::now();
        const char c[2] = {word[i % 9], 0};
        app.context()->ProcessTextInput(Rml::String(c));
        app.frame({.wait = false, .forceRender = true});
        typing.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    const double typedMs = std::chrono::duration<double, std::milli>(Clock::now() - typingStart).count();
    printSummary("keystroke to frame", typing);

    // How long after the last keystroke the colors are current again
    const auto settleStart = Clock::now();
    while (spike.parsed() == false && Clock::now() - settleStart < std::chrono::seconds(30))
        app.frame({.wait = true});
    const double settleMs = std::chrono::duration<double, std::milli>(Clock::now() - settleStart).count();
    std::printf("background reparses during %.0f ms of typing: %d (last took %.1f ms)\n", typedMs,
                spike.treesInstalled() - treesBefore, editor->syntax()->lastParseMs());
    std::printf("colors current again after the last keystroke: %.1f ms\n", settleMs);
    std::printf("text pieces after typing: %zu\n", editor->buffer().pieceCount());
    std::printf("renderer: %s\n", app.window().rendererName());
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const Options options = parseArgs(argc, argv);
    tmui::Resources::mount("spike", TMUI_RESOURCES(spike));

    tmui::AppOptions appOptions{.window = {.title = "CodeMan spike", .width = 1200, .height = 800}, .theme = options.theme};
    if (options.bench)
        appOptions.window.vsync = false;
    auto app = tmui::App::create(appOptions);
    if (!app)
        return 1;
    Rml::Debugger::Initialise(app->context());
    cm::EditorElement::registerElement();

    Rml::ElementDocument* document = app->loadDocument("spike://spike.rml");
    if (!document)
        return 1;
    auto* editor = rmlui_dynamic_cast<cm::EditorElement*>(document->GetElementById("editor"));
    if (!editor) {
        std::fprintf(stderr, "cm-editor didn't load\n");
        return 1;
    }
    Spike spike(*app, document, editor);

    if (options.selftest) {
        SelfTest test(*app, spike, options.selftestDir);
        if (!options.selftestDir.empty())
            fs::create_directories(options.selftestDir);
        return test.run();
    }
    if (options.bench)
        return bench(*app, spike, options.lines);

    if (options.lsp) {
        const std::string path = (fs::path(CM_SPIKE_SAMPLE_DIR) / "main.cpp").string();
        spike.open(readFile(path), "sample/main.cpp", false);
        spike.startLanguageServer(path, options.clangd);
    } else if (!options.file.empty()) {
        spike.open(readFile(options.file), fs::path(options.file).filename().string(), true);
    } else {
        spike.open(generateSource(options.lines), "generated.cpp", true);
    }
    editor->Focus(true);

    if (!options.screenshot.empty()) {
        // With --lsp, give clangd a moment to report
        const auto deadline = Clock::now() + std::chrono::seconds(options.lsp ? 20 : 0);
        while (Clock::now() < deadline && spike.diagnosticsReceived() == 0)
            app->frame({.wait = true});
        for (int i = 0; i < 3; ++i) {
            app->frame({.wait = false, .forceRender = true});
            spike.afterFrame();
        }
        app->frame({.wait = false, .forceRender = true, .screenshot = options.screenshot});
        if (options.lsp)
            std::printf("diagnostics received: %zu\n", editor->diagnostics().size());
        return 0;
    }

    SDL_Window* window = app->window().sdlWindow();
    for (;;) {
        const tmui::FrameResult result = app->frame();
        if (!result.running)
            break;
        if (result.rendered)
            spike.afterFrame();
        // F8: RmlUi's debugger
        if (SDL_GetKeyboardFocus() == window && SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F8]) {
            Rml::Debugger::SetVisible(!Rml::Debugger::IsVisible());
            while (SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_F8])
                SDL_PumpEvents();
        }
    }
    return 0;
}
