#include "FindInFiles.hpp"

#include "core/TextFile.hpp"
#include "project/GitIgnore.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <system_error>

namespace cm {

namespace fs = std::filesystem;

namespace {

/** Lines longer than this are shown cut down to the part around the match */
constexpr std::size_t shownLine = 240;

std::vector<std::string> splitMask(std::string_view mask)
{
    std::vector<std::string> parts;
    std::string part;
    for (char c : mask) {
        if (c == ',' || c == ';') {
            if (!part.empty())
                parts.push_back(part);
            part.clear();
        } else if (c != ' ') {
            part += c;
        }
    }
    if (!part.empty())
        parts.push_back(part);
    return parts;
}

} // namespace

FindInFiles::~FindInFiles() { cancel(); }

void FindInFiles::cancel()
{
    if (cancelled_)
        *cancelled_ = true;
    if (thread_.joinable())
        thread_.join();
    running_ = false;
}

bool FindInFiles::maskAllows(std::string_view mask, std::string_view name)
{
    const auto parts = splitMask(mask);
    bool anyInclude = false, included = false;
    for (const std::string& part : parts) {
        if (part[0] == '!') {
            if (globMatch(std::string_view(part).substr(1), name))
                return false;
            continue;
        }
        anyInclude = true;
        if (globMatch(part, name))
            included = true;
    }
    return !anyInclude || included;
}

std::vector<LineMatch> FindInFiles::searchText(const Matcher& matcher, std::string_view text, std::size_t limit)
{
    std::vector<LineMatch> out;
    const auto ranges = matcher.findAll(text, limit);
    // Walk lines along with the matches, which come in order
    std::size_t line = 0, lineStart = 0, scanned = 0;
    for (const auto& [from, to] : ranges) {
        while (scanned < from) {
            const std::size_t next = text.find('\n', scanned);
            if (next == std::string_view::npos || next >= from) {
                scanned = from;
                break;
            }
            ++line;
            lineStart = next + 1;
            scanned = next + 1;
        }
        std::size_t lineEnd = text.find('\n', from);
        if (lineEnd == std::string_view::npos)
            lineEnd = text.size();
        if (lineEnd > lineStart && text[lineEnd - 1] == '\r')
            --lineEnd;
        LineMatch m;
        m.line = line;
        m.offset = from;
        m.length = std::min(to, std::max(lineEnd, from)) - from;
        std::size_t shownFrom = lineStart, shownTo = lineEnd;
        if (shownTo - shownFrom > shownLine) {
            shownFrom = std::max(lineStart, from > shownLine / 3 ? from - shownLine / 3 : 0);
            shownTo = std::min(lineEnd, shownFrom + shownLine);
            // Don't cut a character in half
            while (shownFrom > lineStart && (static_cast<unsigned char>(text[shownFrom]) & 0xC0) == 0x80)
                --shownFrom;
            while (shownTo < lineEnd && (static_cast<unsigned char>(text[shownTo]) & 0xC0) == 0x80)
                ++shownTo;
        }
        m.lineText = std::string(text.substr(shownFrom, shownTo - shownFrom));
        m.column = from - shownFrom;
        m.length = std::min(m.length, m.lineText.size() - std::min(m.column, m.lineText.size()));
        out.push_back(std::move(m));
    }
    return out;
}

void FindInFiles::start(const fs::path& root, std::shared_ptr<const Matcher> matcher, FindInFilesOptions options,
                        std::function<void(std::vector<FileMatches>)> batch, std::function<void(FindInFilesSummary)> done)
{
    cancel();
    cancelled_ = std::make_shared<std::atomic<bool>>(false);
    running_ = true;
    thread_ = std::thread([this, root, matcher = std::move(matcher), options = std::move(options), batch = std::move(batch),
                           done = std::move(done), cancelled = cancelled_] {
        const auto started = std::chrono::steady_clock::now();
        FindInFilesSummary summary;

        // Walk the folders: excluded names and ignored paths are left out, along with everything inside them
        std::vector<fs::path> files;
        GitIgnore ignore;
        struct Pending {
            fs::path folder;
            std::string relative; // "" or "a/b"
        };
        std::vector<Pending> stack{{root, ""}};
        while (!stack.empty() && !*cancelled) {
            Pending at = std::move(stack.back());
            stack.pop_back();
            if (options.useGitIgnore)
                ignore.addFile(at.folder, at.relative);
            std::error_code ec;
            std::vector<std::pair<fs::path, bool>> entries;
            for (fs::directory_iterator it(at.folder, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                std::error_code typeError;
                const bool directory = it->is_directory(typeError) && !it->is_symlink(typeError);
                entries.emplace_back(it->path(), directory);
            }
            std::sort(entries.begin(), entries.end());
            // Folders go on the stack in reverse, so they come off in name order
            std::vector<Pending> folders;
            for (const auto& [path, directory] : entries) {
                const std::string name = path.filename().string();
                if (options.excludes.matches(name))
                    continue;
                const std::string relative = at.relative.empty() ? name : at.relative + "/" + name;
                if (options.useGitIgnore && ignore.ignored(relative, directory))
                    continue;
                if (directory)
                    folders.push_back({path, relative});
                else if (maskAllows(options.fileMask, name))
                    files.push_back(path);
            }
            for (auto it = folders.rbegin(); it != folders.rend(); ++it)
                stack.push_back(std::move(*it));
        }

        // Search them on several threads, each taking the next file
        std::atomic<std::size_t> next{0};
        std::atomic<std::size_t> found{0};
        std::atomic<std::size_t> searched{0};
        std::atomic<bool> truncated{false};
        std::mutex deliver;
        auto worker = [&] {
            std::vector<FileMatches> pending;
            auto flush = [&] {
                if (pending.empty())
                    return;
                std::lock_guard lock(deliver);
                batch(std::move(pending));
                pending.clear();
            };
            auto lastFlush = std::chrono::steady_clock::now();
            for (std::size_t i = next++; i < files.size() && !*cancelled && !truncated; i = next++) {
                const fs::path path = files[i].lexically_normal();
                std::string text;
                if (auto open = options.openFiles.find(path); open != options.openFiles.end()) {
                    text = open->second.text();
                } else {
                    TextFile file = readTextFile(path, options.maxFileSize);
                    if (!file.ok || file.binary)
                        continue;
                    text = std::move(file.text);
                }
                ++searched;
                const std::size_t room = options.maxMatches - std::min(options.maxMatches, found.load());
                if (room == 0) {
                    truncated = true;
                    break;
                }
                auto matches = searchText(*matcher, text, room);
                if (matches.empty())
                    continue;
                if (found.fetch_add(matches.size()) + matches.size() >= options.maxMatches)
                    truncated = true;
                pending.push_back({path, std::move(matches)});
                const auto now = std::chrono::steady_clock::now();
                if (pending.size() >= 32 || now - lastFlush > std::chrono::milliseconds(50)) {
                    flush();
                    lastFlush = now;
                }
            }
            flush();
        };
        const unsigned count = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
        std::vector<std::thread> threads;
        for (unsigned k = 1; k < count; ++k)
            threads.emplace_back(worker);
        worker();
        for (auto& t : threads)
            t.join();

        summary.files = searched;
        summary.matches = std::min(found.load(), options.maxMatches);
        summary.truncated = truncated;
        summary.cancelled = *cancelled;
        summary.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        running_ = false;
        done(summary);
    });
}

} // namespace cm
