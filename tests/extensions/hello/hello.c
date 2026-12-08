// A code extension for the extension host's tests: each command exercises a host call or a way to fail.
// Built by tests/extensions/build.sh; the .wasm is checked in, so the tests don't need the WASI SDK.

#include "extension.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INFO CODEMAN_EXTENSION_TYPES_LEVEL_INFO
#define WARNING CODEMAN_EXTENSION_TYPES_LEVEL_WARNING

static extension_string_t str(const char* text)
{
    extension_string_t s;
    extension_string_set(&s, text);
    return s;
}

static void say(codeman_extension_host_level_t level, const char* text)
{
    extension_string_t s = str(text);
    codeman_extension_host_log(level, &s);
}

/** "<prefix><text>" in the log, for a string that isn't null-terminated */
static void sayWith(const char* prefix, const extension_string_t* text)
{
    size_t n = strlen(prefix);
    char* line = malloc(n + text->len + 1);
    memcpy(line, prefix, n);
    memcpy(line + n, text->ptr, text->len);
    line[n + text->len] = 0;
    say(INFO, line);
    free(line);
}

static void add(const char* id, const char* title)
{
    extension_string_t i = str(id), t = str(title), err;
    if (!codeman_extension_host_register_command(&i, &t, &err)) {
        // An expected refusal, said in the log
        say(WARNING, "refused");
        extension_string_free(&err);
    }
}

static bool is(const extension_string_t* s, const char* text)
{
    return s->len == strlen(text) && memcmp(s->ptr, text, s->len) == 0;
}

/** "<root>/<relative>", or just <relative> without a project */
static extension_string_t inRoot(const char* relative)
{
    extension_string_t root, out;
    if (!codeman_extension_workspace_root(&root)) {
        extension_string_dup(&out, relative);
        return out;
    }
    size_t n = strlen(relative);
    out.len = root.len + 1 + n;
    out.ptr = malloc(out.len);
    memcpy(out.ptr, root.ptr, root.len);
    out.ptr[root.len] = '/';
    memcpy(out.ptr + root.len + 1, relative, n);
    extension_string_free(&root);
    return out;
}

bool exports_extension_activate(extension_string_t* err)
{
    say(INFO, "activating");
    printf("from stdout\npartial");
    fflush(stdout);
    add("hello.greet", "Say Hello");
    add("other.thing", "Not Mine"); // refused: not under "hello."
    add("hello.taken", "Hijacked"); // the host allows it; the self-test's app has its own, and refuses
    codeman_extension_workspace_subscribe(CODEMAN_EXTENSION_TYPES_EVENT_KINDS_SAVED |
                                          CODEMAN_EXTENSION_TYPES_EVENT_KINDS_CHANGED |
                                          CODEMAN_EXTENSION_TYPES_EVENT_KINDS_PROJECT);
    (void)err;
    return true;
}

void exports_extension_on_event(extension_event_t* event)
{
    switch (event->tag) {
    case CODEMAN_EXTENSION_TYPES_EVENT_SAVED: sayWith("event saved ", &event->val.saved); break;
    case CODEMAN_EXTENSION_TYPES_EVENT_CHANGED: sayWith("event changed ", &event->val.changed); break;
    case CODEMAN_EXTENSION_TYPES_EVENT_PROJECT_OPENED: sayWith("event project ", &event->val.project_opened); break;
    case CODEMAN_EXTENSION_TYPES_EVENT_PROJECT_CLOSED: say(INFO, "event project closed"); break;
    default: say(INFO, "event other"); break;
    }
    extension_event_free(event);
}

/** Writes hello.txt in the project, reads it back, lists the project, and tries a file outside it */
static void files(void)
{
    extension_string_t path = inRoot("out/hello.txt"), text = str("written by hello\n"), err, got;
    if (codeman_extension_workspace_write_file(&path, &text, &err))
        say(INFO, "wrote");
    else {
        sayWith("write failed: ", &err);
        extension_string_free(&err);
    }
    if (codeman_extension_workspace_read_file(&path, &got, &err)) {
        sayWith("read ", &got);
        extension_string_free(&got);
    } else {
        sayWith("read failed: ", &err);
        extension_string_free(&err);
    }
    extension_string_free(&path);

    extension_string_t dir = inRoot("out");
    codeman_extension_workspace_list_dir_entry_t entries;
    if (codeman_extension_workspace_list_dir(&dir, &entries, &err)) {
        for (size_t i = 0; i < entries.len; ++i)
            sayWith(entries.ptr[i].is_dir ? "dir " : "file ", &entries.ptr[i].name);
        codeman_extension_workspace_list_dir_entry_free(&entries);
    } else {
        sayWith("list failed: ", &err);
        extension_string_free(&err);
    }
    extension_string_free(&dir);

    extension_string_t outside = inRoot("../outside.txt");
    if (codeman_extension_workspace_write_file(&outside, &text, &err))
        say(INFO, "wrote outside");
    else {
        sayWith("outside refused: ", &err);
        extension_string_free(&err);
    }
    extension_string_free(&outside);
}

/** Puts "<<" before and ">>" after the focused editor's selection, as one edit */
static void wrap(void)
{
    codeman_extension_workspace_selection_t sel;
    if (!codeman_extension_workspace_current_selection(&sel)) {
        say(INFO, "no selection");
        return;
    }
    codeman_extension_types_position_t from = sel.anchor, to = sel.caret;
    if (to.line < from.line || (to.line == from.line && to.column < from.column)) {
        from = sel.caret;
        to = sel.anchor;
    }
    codeman_extension_workspace_text_edit_t edits[2] = {
        {{from, from}, str("<<")},
        {{to, to}, str(">>")},
    };
    codeman_extension_workspace_list_text_edit_t list = {edits, 2};
    extension_string_t err;
    if (codeman_extension_workspace_apply_edits(&sel.path, &list, &err))
        sayWith("wrapped ", &sel.path);
    else {
        sayWith("edit failed: ", &err);
        extension_string_free(&err);
    }
    codeman_extension_workspace_selection_free(&sel);
}

// --- Its tool window, hello.panel: a counter, a filter and a list ---

static int count = 0;
static char query[256] = "";

static const char* panelMarkup =
    "<column gap=\"small\">"
    "  <row align=\"between\"><text style=\"title\">Clicked {{count}} times</text>"
    "    <button variant=\"secondary\" on-click=\"add\" value=\"one\">Add one</button></row>"
    "  <field name=\"query\" placeholder=\"Filter\" value=\"{{query}}\" on-change=\"filter\"/>"
    "  <checkbox label=\"Show hidden\" on-change=\"toggle\"/>"
    "  <for each=\"fruit in fruits\"><item title=\"{{fruit}}\" detail=\"#{{index}}\" on-click=\"open\" value=\"{{fruit}}\"/></for>"
    "  <if not=\"fruits\"><text tone=\"muted\">Nothing matches {{query}}</text></if>"
    "</column>";

/** The data: the count, the query, and the fruits that have the query in them */
static char* panelData(void)
{
    static const char* fruits[] = {"Apple", "Banana", "Cherry"};
    char* data = malloc(1024);
    int n = snprintf(data, 1024, "{\"count\": %d, \"query\": \"", count);
    for (const char* q = query; *q && n < 900; ++q) {
        if (*q == '"' || *q == '\\')
            data[n++] = '\\';
        if ((unsigned char)*q >= 0x20)
            data[n++] = *q;
    }
    n += snprintf(data + n, 1024 - n, "\", \"fruits\": [");
    bool first = true;
    for (int i = 0; i < 3; ++i)
        if (strstr(fruits[i], query)) {
            n += snprintf(data + n, 1024 - n, "%s\"%s\"", first ? "" : ", ", fruits[i]);
            first = false;
        }
    snprintf(data + n, 1024 - n, "]}");
    return data;
}

/** Sets the window's markup and data, or only its data; says in the log if it's refused */
static void showPanel(bool markup)
{
    char* json = panelData();
    extension_string_t id = str("hello.panel"), data = str(json), err;
    bool ok;
    if (markup) {
        extension_string_t m = str(panelMarkup);
        ok = codeman_extension_window_set_panel(&id, &m, &data, &err);
    } else {
        ok = codeman_extension_window_update_panel(&id, &data, &err);
    }
    if (!ok) {
        sayWith("panel refused: ", &err);
        extension_string_free(&err);
    }
    free(json);
}

void exports_extension_on_panel_event(extension_string_t* panel, extension_string_t* name, extension_string_t* value)
{
    if (is(name, "shown")) {
        say(INFO, "panel shown");
        showPanel(true);
    } else if (is(name, "hidden")) {
        say(INFO, "panel hidden");
    } else if (is(name, "add")) {
        ++count;
        sayWith("add ", value);
        showPanel(false);
    } else if (is(name, "filter")) {
        size_t n = value->len < sizeof query - 1 ? value->len : sizeof query - 1;
        memcpy(query, value->ptr, n);
        query[n] = 0;
        sayWith("filter ", value);
        showPanel(false);
    } else {
        // open, toggle: what was chosen
        char line[64];
        snprintf(line, sizeof line, "%.*s ", (int)name->len, (const char*)name->ptr);
        sayWith(line, value);
    }
    extension_string_free(panel);
    extension_string_free(name);
    extension_string_free(value);
}

bool exports_extension_run_command(extension_string_t* id, extension_string_t* err)
{
    if (is(id, "hello.greet")) {
        extension_string_t m = str("Hello from WebAssembly");
        codeman_extension_host_show_message(INFO, &m);
        return true;
    }
    if (is(id, "hello.run") || is(id, "hello.push")) {
        // test.command is harmless; vcs.push isn't something an extension may run
        extension_string_t c = str(is(id, "hello.run") ? "test.command" : "vcs.push");
        sayWith(codeman_extension_host_execute_command(&c) ? "ran " : "didn't run ", &c);
        return true;
    }
    if (is(id, "hello.files")) {
        files();
        return true;
    }
    if (is(id, "hello.protected")) {
        // Files the build or git act on by themselves: each write is refused, and says why
        static const char* const paths[] = {"sub/CMakeLists.txt", "cmake/x.cmake", "app/build.gradle.kts", "pom.xml",
                                            ".GIT./config", "sub/.git/hooks/pre-commit", "GIT~1/config",
                                            "x/settings.gradle", ".g\xE2\x80\x8Bit/config", "b/CMakeCache.txt"};
        for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i) {
            extension_string_t path = inRoot(paths[i]), text = str("x\n"), err;
            if (codeman_extension_workspace_write_file(&path, &text, &err)) {
                sayWith("wrote ", &path);
            } else {
                sayWith("refused: ", &err);
                extension_string_free(&err);
            }
            extension_string_free(&path);
        }
        return true;
    }
    if (is(id, "hello.granted")) {
        codeman_extension_host_permissions_t p = codeman_extension_host_granted();
        char line[96] = "granted";
        if (!p)
            strcat(line, " nothing");
        if (p & CODEMAN_EXTENSION_TYPES_PERMISSIONS_FILES)
            strcat(line, " files");
        if (p & CODEMAN_EXTENSION_TYPES_PERMISSIONS_PROCESS)
            strcat(line, " process");
        if (p & CODEMAN_EXTENSION_TYPES_PERMISSIONS_NETWORK)
            strcat(line, " network");
        if (p & CODEMAN_EXTENSION_TYPES_PERMISSIONS_COMMANDS)
            strcat(line, " commands");
        say(INFO, line);
        return true;
    }
    if (is(id, "hello.cat")) {
        // cat gives back its input: the program's output, through the process permission
        extension_string_t program = str("cat"), input = str("piped in"), err;
        extension_list_string_t args = {NULL, 0};
        codeman_extension_process_output_t output;
        if (codeman_extension_process_run(&program, &args, NULL, &input, &output, &err)) {
            char line[64];
            snprintf(line, sizeof line, "exit %d: ", (int)output.exit_code);
            sayWith(line, &output.output);
            codeman_extension_process_output_free(&output);
        } else {
            sayWith("run refused: ", &err);
            extension_string_free(&err);
        }
        return true;
    }
    if (is(id, "hello.sleep")) {
        // A program that takes long: the wait isn't the call's time, and stopping the extension ends it
        extension_string_t program = str("sleep"), thirty = str("30"), err;
        extension_list_string_t args = {&thirty, 1};
        codeman_extension_process_output_t output;
        if (codeman_extension_process_run(&program, &args, NULL, NULL, &output, &err)) {
            say(INFO, "slept");
            codeman_extension_process_output_free(&output);
        } else {
            sayWith("run refused: ", &err);
            extension_string_free(&err);
        }
        return true;
    }
    if (is(id, "hello.fetch")) {
        extension_string_t title = str("URL"), placeholder = str(""), value = str(""), url;
        if (!codeman_extension_window_input(&title, &placeholder, &value, &url))
            return true;
        codeman_extension_network_request_t request = {str("GET"), url, {NULL, 0}, {false}};
        codeman_extension_network_response_t response;
        extension_string_t err;
        if (codeman_extension_network_fetch(&request, &response, &err)) {
            char line[64];
            snprintf(line, sizeof line, "status %d: ", (int)response.status);
            sayWith(line, &response.body);
            codeman_extension_network_response_free(&response);
        } else {
            sayWith("fetch failed: ", &err);
            extension_string_free(&err);
        }
        extension_string_free(&url);
        return true;
    }
    if (is(id, "hello.server")) {
        extension_string_t languages[1] = {str("cpp")};
        extension_string_t command[2] = {str("bin/hello-lsp"), str("--stdio")};
        codeman_extension_servers_language_server_t server = {
            str("hello.lsp"), str("Hello LSP"), {languages, 1}, {command, 2}, {false}, {false}};
        extension_string_t err;
        if (codeman_extension_servers_register_language_server(&server, &err)) {
            say(INFO, "server added");
        } else {
            sayWith("server refused: ", &err);
            extension_string_free(&err);
        }
        return true;
    }
    if (is(id, "hello.debug")) {
        extension_string_t command[1] = {str("hello-dap")};
        codeman_extension_servers_debug_adapter_t adapter = {str("hello.dap"), str("Hello DAP"), {command, 1}};
        extension_string_t err;
        if (!codeman_extension_servers_register_debug_adapter(&adapter, &err)) {
            sayWith("adapter refused: ", &err);
            extension_string_free(&err);
            return true;
        }
        extension_string_t which = str("hello.dap"), name = str("Hello Session"), config = str("{\"program\": \"demo\"}");
        if (codeman_extension_servers_start_debugging(&which, &name, &config, &err)) {
            say(INFO, "debugging");
        } else {
            sayWith("debug refused: ", &err);
            extension_string_free(&err);
        }
        return true;
    }
    if (is(id, "hello.panel")) {
        showPanel(true);
        return true;
    }
    if (is(id, "hello.badpanel")) {
        // Not CodeMan's markup, and a window it didn't declare: both refused, with why
        extension_string_t panel = str("hello.panel"), markup = str("<column>\n<img src=\"/etc/passwd\"/></column>"),
                           data = str("{}"), other = str("hello.nope"), fine = str("<text>x</text>"), err;
        if (!codeman_extension_window_set_panel(&panel, &markup, &data, &err)) {
            sayWith("panel refused: ", &err);
            extension_string_free(&err);
        }
        if (!codeman_extension_window_set_panel(&other, &fine, &data, &err)) {
            sayWith("panel refused: ", &err);
            extension_string_free(&err);
        }
        return true;
    }
    if (is(id, "hello.edit")) {
        // An editing command, on whatever the focused editor has
        extension_string_t c = str("edit.moveLineDown");
        sayWith(codeman_extension_host_execute_command(&c) ? "ran " : "didn't run ", &c);
        return true;
    }
    if (is(id, "hello.wrap")) {
        wrap();
        return true;
    }
    if (is(id, "hello.docs")) {
        extension_list_string_t docs;
        codeman_extension_workspace_documents(&docs);
        for (size_t i = 0; i < docs.len; ++i)
            sayWith("doc ", &docs.ptr[i]);
        extension_list_string_free(&docs);
        return true;
    }
    if (is(id, "hello.open")) {
        extension_string_t path = inRoot("out/hello.txt"), err2;
        uint32_t line = 0;
        if (!codeman_extension_workspace_open(&path, &line, &err2)) {
            sayWith("open failed: ", &err2);
            extension_string_free(&err2);
        } else
            say(INFO, "opened");
        extension_string_free(&path);
        return true;
    }
    if (is(id, "hello.status")) {
        extension_string_t sid = str("hello"), label = str("Hello!"), tip = str("From the hello extension"),
                           cmd = str("hello.greet");
        codeman_extension_window_set_status(&sid, &label, &tip, &cmd);
        return true;
    }
    if (is(id, "hello.pick")) {
        extension_string_t title = str("Pick a fruit");
        extension_string_t fruit[3] = {str("Apple"), str("Banana"), str("Cherry")};
        extension_list_string_t items = {fruit, 3};
        uint32_t chosen;
        if (codeman_extension_window_quick_pick(&title, &items, &chosen))
            sayWith("picked ", &fruit[chosen]);
        else
            say(INFO, "picked nothing");
        return true;
    }
    if (is(id, "hello.ask")) {
        extension_string_t title = str("Name"), placeholder = str("Your name"), value = str("World"), typed;
        if (codeman_extension_window_input(&title, &placeholder, &value, &typed)) {
            sayWith("typed ", &typed);
            extension_string_free(&typed);
        } else
            say(INFO, "typed nothing");
        return true;
    }
    if (is(id, "hello.fail")) {
        extension_string_dup(err, "it didn't work");
        return false;
    }
    if (is(id, "hello.spam")) {
        for (int i = 0; i < 5000; ++i)
            say(INFO, "spam");
        return true;
    }
    if (is(id, "hello.longline")) {
        // 100 KB without a line end
        for (int i = 0; i < 1000; ++i)
            fputs("0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789",
                  stdout);
        fflush(stdout);
        return true;
    }
    if (is(id, "hello.alloc")) {
        // Used, so the compiler can't drop the allocation
        volatile char* p = malloc(256u << 20);
        if (p)
            p[(256u << 20) - 1] = 1;
        say(INFO, p ? "allocated 256 MB" : "allocation failed");
        free((void*)p);
        return true;
    }
    if (is(id, "hello.loop")) {
        for (volatile int i = 0;; ++i) {
        }
    }
    if (is(id, "hello.trap"))
        __builtin_trap();
    extension_string_dup(err, "unknown command");
    return false;
}
