#pragma once

// The project's symbols, for Go to Class and Go to Symbol: what each file's outline query finds (classes, structs,
// functions, fields, macros, CMake targets), with the item holding each one as its container. Files are read and
// parsed on a worker thread; a file whose size and modification time haven't changed keeps what was found before.
// A language server's workspace/symbol answers are merged in by the workbench, so this works without one.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

class Syntax;

struct Symbol {
    std::string name;
    /** From the outline query: "class", "struct", "function", "field", "macro", "namespace", "target", ... */
    std::string kind;
    /** The items holding it, outermost first, joined by "::" ("shapes::Circle"); empty at the top */
    std::string container;
    /** The file, relative to the project with forward slashes */
    std::string file;
    /** Where its name starts: bytes, and the line (0-based) */
    std::size_t offset = 0;
    std::size_t line = 0;
};

/** Kinds Go to Class lists: types */
bool isClassKind(std::string_view kind);

/** [text]'s symbols, from [syntax]'s outline query ([syntax] is parsed again for it); [file] is what they'll say */
std::vector<Symbol> symbolsOf(const std::string& text, Syntax& syntax, const std::string& file);

class SymbolIndex {
public:
    struct Match {
        const Symbol* symbol = nullptr;
        int score = 0;
        /** Matched bytes of the name, for highlighting */
        std::vector<int> positions;
    };

    /** A file's symbols, and the size and time they were found at */
    struct FileEntry {
        std::uintmax_t size = 0;
        std::int64_t time = 0;
        std::vector<Symbol> symbols;
    };

    /** Replaces everything: what a worker found (see build()) */
    void set(std::map<std::string, FileEntry> files);
    const std::map<std::string, FileEntry>& files() const { return files_; }
    std::size_t size() const { return count_; }

    /**
     * The best [count] symbols for [query], best first. [classes] keeps to types. A query with "::" or "." matches
     * the container too ("Circle::area"). Exact names first, then names starting with the query, then the rest
     */
    std::vector<Match> search(std::string_view query, bool classes, std::size_t count = 60) const;

    /**
     * What a worker thread does: each of [files] (relative to [root]) whose language [syntaxFor] gives an outline for
     * (by file name), read and parsed again unless [previous] has it at the same size and time. [cancelled] stops it
     * early. Files over 4 MB are left out
     */
    static std::map<std::string, FileEntry> build(const std::filesystem::path& root, const std::vector<std::string>& files,
                                                  const std::map<std::string, FileEntry>& previous,
                                                  const std::function<Syntax*(const std::filesystem::path&)>& syntaxFor,
                                                  const std::function<bool()>& cancelled = {});

private:
    std::map<std::string, FileEntry> files_;
    std::size_t count_ = 0;
};

} // namespace cm
