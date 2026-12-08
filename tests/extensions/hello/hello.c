// A code extension for the extension host's tests: each command exercises a host call or a way to fail.
// Built by tests/extensions/build.sh; the .wasm is checked in, so the tests don't need the WASI SDK.

#include "extension.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void say(codeman_extension_host_level_t level, const char* text)
{
    extension_string_t s;
    extension_string_set(&s, text);
    codeman_extension_host_log(level, &s);
}

static bool add(const char* id, const char* title, extension_string_t* err)
{
    extension_string_t i, t;
    extension_string_set(&i, id);
    extension_string_set(&t, title);
    codeman_extension_host_result_void_string_t result;
    if (codeman_extension_host_register_command(&i, &t, &result.val.err)) {
        return true;
    }
    // An expected refusal, said in the log
    say(CODEMAN_EXTENSION_HOST_LEVEL_WARNING, "refused");
    extension_string_free(&result.val.err);
    (void)err;
    return false;
}

static bool is(const extension_string_t* s, const char* text)
{
    return s->len == strlen(text) && memcmp(s->ptr, text, s->len) == 0;
}

bool exports_extension_activate(extension_string_t* err)
{
    say(CODEMAN_EXTENSION_HOST_LEVEL_INFO, "activating");
    printf("from stdout\npartial");
    fflush(stdout);
    add("hello.greet", "Say Hello", err);
    add("other.thing", "Not Mine", err); // refused: not under "hello."
    add("hello.taken", "Hijacked", err); // the host allows it; the self-test's app has its own, and refuses
    return true;
}

bool exports_extension_run_command(extension_string_t* id, extension_string_t* err)
{
    if (is(id, "hello.greet")) {
        extension_string_t m;
        extension_string_set(&m, "Hello from WebAssembly");
        codeman_extension_host_show_message(CODEMAN_EXTENSION_HOST_LEVEL_INFO, &m);
        return true;
    }
    if (is(id, "hello.run")) {
        extension_string_t c;
        extension_string_set(&c, "test.command");
        say(CODEMAN_EXTENSION_HOST_LEVEL_INFO,
            codeman_extension_host_execute_command(&c) ? "ran test.command" : "test.command didn't run");
        return true;
    }
    if (is(id, "hello.fail")) {
        extension_string_dup(err, "it didn't work");
        return false;
    }
    if (is(id, "hello.spam")) {
        for (int i = 0; i < 5000; ++i)
            say(CODEMAN_EXTENSION_HOST_LEVEL_INFO, "spam");
        return true;
    }
    if (is(id, "hello.alloc")) {
        // Used, so the compiler can't drop the allocation
        volatile char* p = malloc(256u << 20);
        if (p)
            p[(256u << 20) - 1] = 1;
        say(CODEMAN_EXTENSION_HOST_LEVEL_INFO, p ? "allocated 256 MB" : "allocation failed");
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
