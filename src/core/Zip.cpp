#include "Zip.hpp"

#include <miniz.h>

#include <cstdio>
#include <fstream>

namespace cm {

namespace fs = std::filesystem;

bool safeZipName(const std::string& name)
{
    if (name.empty() || name[0] == '/' || name[0] == '\\' || name.find('\\') != std::string::npos ||
        name.find(':') != std::string::npos || name.find('\0') != std::string::npos)
        return false;
    // Each part: not "..", and not empty except as a trailing "/" (a folder)
    std::size_t start = 0;
    while (start < name.size()) {
        std::size_t slash = name.find('/', start);
        if (slash == std::string::npos)
            slash = name.size();
        const std::string part = name.substr(start, slash - start);
        if (part == ".." || (part.empty() && slash != name.size() - 1))
            return false;
        start = slash + 1;
    }
    return true;
}

bool extractZip(const fs::path& zipPath, const fs::path& dest, std::string& error,
                const std::function<bool()>& cancelled)
{
    return extractZip(zipPath, dest, error, cancelled, {});
}

bool extractZip(const fs::path& zipPath, const fs::path& dest, std::string& error,
                const std::function<bool()>& cancelled, const ZipLimits& limits)
{
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_file(&zip, zipPath.string().c_str(), 0)) {
        error = "it isn't a zip archive";
        return false;
    }
    struct Closer {
        mz_zip_archive* zip;
        ~Closer() { mz_zip_reader_end(zip); }
    } closer{&zip};

    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    if (limits.entries && count > limits.entries) {
        error = "it holds more than " + std::to_string(limits.entries) + " files";
        return false;
    }
    std::vector<mz_zip_archive_file_stat> stats(count);
    std::uintmax_t declared = 0;
    // Every name first: a bad one means nothing gets written
    for (mz_uint i = 0; i < count; ++i) {
        if (!mz_zip_reader_file_stat(&zip, i, &stats[i])) {
            error = "entry " + std::to_string(i) + " can't be read";
            return false;
        }
        if (!safeZipName(stats[i].m_filename)) {
            error = std::string("it names a file outside its folder: ") + stats[i].m_filename;
            return false;
        }
        const bool unix = (stats[i].m_version_made_by >> 8) == 3;
        const unsigned type = (stats[i].m_external_attr >> 16) & 0170000;
        if (unix && type == 0120000) {
            error = std::string("it holds a symbolic link: ") + stats[i].m_filename;
            return false;
        }
        declared += stats[i].m_uncomp_size;
        if (limits.bytes && declared > limits.bytes) {
            error = "it unpacks to more than " + std::to_string(limits.bytes / (1024 * 1024)) + " MB";
            return false;
        }
    }
    // What's really written, in case an entry's header lies about its size
    struct Sink {
        std::ofstream* stream;
        std::uintmax_t* written;
        std::uintmax_t limit;
    };
    std::uintmax_t written = 0;
    std::error_code ec;
    fs::create_directories(dest, ec);
    if (ec) {
        error = "couldn't create " + dest.string() + ": " + ec.message();
        return false;
    }
    for (mz_uint i = 0; i < count; ++i) {
        if (cancelled && cancelled()) {
            error = "cancelled";
            return false;
        }
        const mz_zip_archive_file_stat& stat = stats[i];
        const fs::path target = dest / fs::path(std::u8string(reinterpret_cast<const char8_t*>(stat.m_filename)));
        if (stat.m_is_directory) {
            fs::create_directories(target, ec);
            continue;
        }
        fs::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "couldn't write " + target.string();
            return false;
        }
        auto write = [](void* opaque, mz_uint64, const void* data, size_t size) -> size_t {
            auto* sink = static_cast<Sink*>(opaque);
            *sink->written += size;
            if (sink->limit && *sink->written > sink->limit)
                return 0;
            sink->stream->write(static_cast<const char*>(data), std::streamsize(size));
            return *sink->stream ? size : 0;
        };
        Sink sink{&out, &written, limits.bytes};
        if (!mz_zip_reader_extract_to_callback(&zip, i, write, &sink, 0) || !out.flush()) {
            if (limits.bytes && written > limits.bytes) {
                error = "it unpacks to more than " + std::to_string(limits.bytes / (1024 * 1024)) + " MB";
                return false;
            }
            error = std::string("couldn't extract ") + stat.m_filename + " (" +
                    mz_zip_get_error_string(mz_zip_get_last_error(&zip)) + ")";
            return false;
        }
        out.close();
#ifndef _WIN32
        const bool unix = (stat.m_version_made_by >> 8) == 3;
        const unsigned mode = stat.m_external_attr >> 16;
        if (unix && (mode & 0111))
            fs::permissions(target, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                            fs::perm_options::add, ec);
#endif
    }
    return true;
}

bool writeZip(const fs::path& path, const std::vector<ZipEntry>& entries)
{
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, path.string().c_str(), 0))
        return false;
    bool ok = true;
    for (const ZipEntry& e : entries)
        ok = ok && mz_zip_writer_add_mem(&zip, e.name.c_str(), e.data.data(), e.data.size(), MZ_DEFAULT_COMPRESSION);
    ok = mz_zip_writer_finalize_archive(&zip) && ok;
    mz_zip_writer_end(&zip);
    return ok;
}

} // namespace cm
