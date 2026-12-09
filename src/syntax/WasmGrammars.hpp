#pragma once

// Grammars built to WebAssembly (a pack's "grammar": {"wasm": ...}), run in wasmtime through tree-sitter's own Wasm
// support. A pack can bring a language this way without a native library for each platform, and the grammar's code
// runs in a sandbox: it reaches only its own memory. One engine serves every grammar; each parser that uses one
// needs a store of its own, as a store is for one thread at a time.

#include <filesystem>
#include <string>

struct TSLanguage;
struct TSParser;

namespace cm {

/** Whether this build can load Wasm grammars (it's built with wasmtime) */
bool wasmGrammarsSupported();

/**
 * Loads the grammar in [file], whose language function is tree_sitter_<name>. Null, with the reason in [error],
 * if it can't. Languages stay loaded for as long as the app runs, like a grammar library's.
 */
const TSLanguage* loadWasmGrammar(const std::filesystem::path& file, const std::string& name, std::string& error);

/**
 * Sets [language] on [parser], giving the parser a Wasm store first if the language needs one. False if the
 * language can't be used (its ABI is one this tree-sitter can't load, or the store couldn't be made).
 */
bool setParserLanguage(TSParser* parser, const TSLanguage* language);

/** Deletes [parser], keeping its Wasm store, if it has one, for the next parser: making one takes milliseconds */
void deleteParser(TSParser* parser);

} // namespace cm
