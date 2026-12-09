// cm-make-icons <icon.svg> <out folder>
//
// Draws the app's icon at each size the platforms ask for, with the lunasvg and miniz the build already has, so
// packaging needs no image tools. Writes <out>/<n>.png (16 to 1024), codeman.ico for Windows (PNG entries, 16 to
// 256) and codeman.icns for macOS (PNG entries, 16 to 1024).

#include <lunasvg.h>
#include <miniz.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<unsigned char>;

Bytes renderPng(const lunasvg::Document& svg, int size)
{
    lunasvg::Bitmap bitmap = svg.renderToBitmap(size, size);
    if (bitmap.isNull())
        return {};
    bitmap.convertToRGBA();
    // The rows may be padded; the PNG writer wants them packed
    Bytes pixels(std::size_t(size) * size * 4);
    for (int y = 0; y < size; ++y)
        std::copy_n(bitmap.data() + std::size_t(y) * bitmap.stride(), std::size_t(size) * 4, pixels.data() + std::size_t(y) * size * 4);
    std::size_t length = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(pixels.data(), size, size, 4, &length);
    if (!png)
        return {};
    Bytes out(static_cast<unsigned char*>(png), static_cast<unsigned char*>(png) + length);
    mz_free(png);
    return out;
}

void putLE(Bytes& out, std::uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out.push_back(static_cast<unsigned char>(value >> (8 * i)));
}

void putBE(Bytes& out, std::uint32_t value)
{
    for (int i = 3; i >= 0; --i)
        out.push_back(static_cast<unsigned char>(value >> (8 * i)));
}

/** An ICO whose entries are PNGs (Windows Vista and later read those at any size) */
Bytes makeIco(const std::map<int, Bytes>& pngs, const std::vector<int>& sizes)
{
    Bytes out;
    putLE(out, 0, 2); // reserved
    putLE(out, 1, 2); // an icon
    putLE(out, std::uint32_t(sizes.size()), 2);
    std::uint32_t offset = 6 + 16 * std::uint32_t(sizes.size());
    for (int size : sizes) {
        const Bytes& png = pngs.at(size);
        out.push_back(static_cast<unsigned char>(size >= 256 ? 0 : size)); // 0 means 256
        out.push_back(static_cast<unsigned char>(size >= 256 ? 0 : size));
        out.push_back(0); // no palette
        out.push_back(0);
        putLE(out, 1, 2);  // planes
        putLE(out, 32, 2); // bits per pixel
        putLE(out, std::uint32_t(png.size()), 4);
        putLE(out, offset, 4);
        offset += std::uint32_t(png.size());
    }
    for (int size : sizes)
        out.insert(out.end(), pngs.at(size).begin(), pngs.at(size).end());
    return out;
}

/** An ICNS whose entries are PNGs, each type with the pixel size macOS expects of it */
Bytes makeIcns(const std::map<int, Bytes>& pngs)
{
    const std::pair<const char*, int> types[] = {
        {"icp4", 16}, {"icp5", 32}, {"icp6", 64}, {"ic07", 128}, {"ic08", 256}, {"ic09", 512}, {"ic10", 1024},
        {"ic11", 32}, {"ic12", 64}, {"ic13", 256}, {"ic14", 512},
    };
    Bytes body;
    for (const auto& [type, size] : types) {
        const Bytes& png = pngs.at(size);
        body.insert(body.end(), type, type + 4);
        putBE(body, std::uint32_t(png.size() + 8));
        body.insert(body.end(), png.begin(), png.end());
    }
    Bytes out = {'i', 'c', 'n', 's'};
    putBE(out, std::uint32_t(body.size() + 8));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool write(const fs::path& path, const Bytes& bytes)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    return bool(out);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: cm-make-icons <icon.svg> <out folder>\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    std::unique_ptr<lunasvg::Document> svg = lunasvg::Document::loadFromData(text);
    if (!svg) {
        std::fprintf(stderr, "cm-make-icons: can't read %s\n", argv[1]);
        return 1;
    }
    const fs::path out = argv[2];
    std::error_code ec;
    fs::create_directories(out, ec);

    std::map<int, Bytes> pngs;
    for (int size : {16, 24, 32, 48, 64, 128, 256, 512, 1024}) {
        pngs[size] = renderPng(*svg, size);
        if (pngs[size].empty() || !write(out / (std::to_string(size) + ".png"), pngs[size])) {
            std::fprintf(stderr, "cm-make-icons: can't write the %d px icon\n", size);
            return 1;
        }
    }
    if (!write(out / "codeman.ico", makeIco(pngs, {16, 24, 32, 48, 64, 128, 256})) || !write(out / "codeman.icns", makeIcns(pngs))) {
        std::fprintf(stderr, "cm-make-icons: can't write the icon files\n");
        return 1;
    }
    return 0;
}
