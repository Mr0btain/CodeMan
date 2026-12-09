#include "WasmGrammars.hpp"

#include <tree_sitter/api.h>

#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

#ifdef CM_WASM_GRAMMARS
#include <wasm.h>
#endif

namespace cm {

namespace fs = std::filesystem;

namespace {

#ifdef CM_WASM_GRAMMARS
// Bigger than any grammar should be: the largest we know of (C#, Verilog) are a few MB as Wasm
constexpr std::uintmax_t maxGrammarBytes = 64u << 20;

// Stores kept for parsers to come: about as many as parse at once (each open editor's job, and the symbol index)
constexpr std::size_t maxSpareStores = 8;

std::string describe(const TSWasmError& error)
{
    std::string kind;
    switch (error.kind) {
    case TSWasmErrorKindParse: kind = "isn't valid WebAssembly"; break;
    case TSWasmErrorKindCompile: kind = "didn't compile"; break;
    case TSWasmErrorKindInstantiate: kind = "couldn't be instantiated"; break;
    case TSWasmErrorKindAllocate: kind = "couldn't get its memory"; break;
    default: kind = "failed"; break;
    }
    if (error.message && *error.message)
        kind += std::string(": ") + error.message;
    return kind;
}

/** The engine every grammar is compiled for, and the store languages are loaded through (one load at a time) */
struct Grammars {
    std::mutex mutex;
    wasm_engine_t* engine = nullptr;
    TSWasmStore* loader = nullptr;
    std::string error;
    /** Stores parsers gave back, each holding instances of the languages it ran, ready for another */
    std::vector<TSWasmStore*> spare;

    Grammars()
    {
        engine = wasm_engine_new();
        if (!engine) {
            error = "the WebAssembly engine couldn't start";
            return;
        }
        TSWasmError wasmError{};
        loader = ts_wasm_store_new(engine, &wasmError);
        if (!loader)
            error = "the grammar runtime " + describe(wasmError);
        std::free(wasmError.message);
    }
    // Never destroyed: the languages loaded through it live as long as the app, like dlopen'd grammars
};

Grammars& grammars()
{
    static Grammars* instance = new Grammars();
    return *instance;
}
#endif

} // namespace

bool wasmGrammarsSupported()
{
#ifdef CM_WASM_GRAMMARS
    return true;
#else
    return false;
#endif
}

const TSLanguage* loadWasmGrammar(const fs::path& file, const std::string& name, std::string& error)
{
#ifdef CM_WASM_GRAMMARS
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(file, ec);
    if (ec || !fs::is_regular_file(file, ec)) {
        error = "no grammar " + file.generic_string();
        return nullptr;
    }
    if (size > maxGrammarBytes) {
        error = file.generic_string() + " is too big for a grammar";
        return nullptr;
    }
    std::ifstream in(file, std::ios::binary);
    std::stringstream bytes;
    bytes << in.rdbuf();
    const std::string wasm = bytes.str();
    if (!in || wasm.size() != size) {
        error = "couldn't read " + file.generic_string();
        return nullptr;
    }

    Grammars& g = grammars();
    std::lock_guard lock(g.mutex);
    if (!g.loader) {
        error = g.error;
        return nullptr;
    }
    TSWasmError wasmError{};
    const TSLanguage* language =
        ts_wasm_store_load_language(g.loader, name.c_str(), wasm.data(), uint32_t(wasm.size()), &wasmError);
    if (!language)
        error = file.generic_string() + " " + describe(wasmError);
    std::free(wasmError.message);
    return language;
#else
    (void)file;
    (void)name;
    error = "this build of CodeMan can't run WebAssembly grammars";
    return nullptr;
#endif
}

bool setParserLanguage(TSParser* parser, const TSLanguage* language)
{
#ifdef CM_WASM_GRAMMARS
    if (language && ts_language_is_wasm(language)) {
        Grammars& g = grammars();
        if (!g.engine)
            return false;
        TSWasmStore* store = nullptr;
        {
            std::lock_guard lock(g.mutex);
            if (!g.spare.empty()) {
                store = g.spare.back();
                g.spare.pop_back();
            }
        }
        if (!store) {
            TSWasmError wasmError{};
            store = ts_wasm_store_new(g.engine, &wasmError); // clones the engine; the parser owns the store
            std::free(wasmError.message);
            if (!store)
                return false;
        }
        ts_parser_set_wasm_store(parser, store);
    }
#endif
    return ts_parser_set_language(parser, language);
}

void deleteParser(TSParser* parser)
{
    if (!parser)
        return;
#ifdef CM_WASM_GRAMMARS
    if (TSWasmStore* store = ts_parser_take_wasm_store(parser)) {
        Grammars& g = grammars();
        std::unique_lock lock(g.mutex);
        if (g.spare.size() < maxSpareStores) {
            g.spare.push_back(store);
        } else {
            lock.unlock();
            ts_wasm_store_delete(store);
        }
    }
#endif
    ts_parser_delete(parser);
}

} // namespace cm
