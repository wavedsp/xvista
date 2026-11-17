#include "ImageLoader.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <lcms2.h>
#include <zlib.h>
#include <sys/stat.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>
#include <jpeglib.h>

namespace xvista {
namespace {
constexpr std::size_t CacheBudget = 64u * 1024 * 1024;

struct PixbufRef {
    GdkPixbuf* pixbuf = nullptr;
    PixbufRef() = default;
    explicit PixbufRef(GdkPixbuf* value) : pixbuf(value) {}
    ~PixbufRef() { if (pixbuf) g_object_unref(pixbuf); }
    PixbufRef(const PixbufRef&) = delete;
    PixbufRef& operator=(const PixbufRef&) = delete;
    void reset(GdkPixbuf* value) { if (pixbuf) g_object_unref(pixbuf); pixbuf = value; }
    GdkPixbuf* release() { auto* value = pixbuf; pixbuf = nullptr; return value; }
};

std::string throwIfError(GError* error, const std::string& fallback)
{
    std::string message = error && error->message ? error->message : fallback;
    if (error) g_error_free(error);
    return message;
}

std::string lowerExtension(const std::string& path)
{
    auto extension = std::filesystem::path(path).extension().string();
    for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return extension;
}

// Format names follow WVista (Magick.NET enum spelling).
std::string formatName(const std::string& loader, const std::string& path)
{
    const auto extension = lowerExtension(path);
    if (loader == "heif") return extension == ".avif" ? "Avif" : extension == ".heif" ? "Heif" : "Heic";
    if (loader == "jpeg") return "Jpeg";
    if (loader == "png") return "Png";
    if (loader == "gif") return "Gif";
    if (loader == "bmp") return "Bmp";
    if (loader == "tiff") return "Tiff";
    if (loader == "webp") return "WebP";
    if (loader == "jxl") return "Jxl";
    if (loader.empty()) return "Unknown";
    std::string name = loader;
    name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    return name;
}

int storedDepth(const std::string& path, const std::string& format)
{
    std::ifstream input(path, std::ios::binary);
    unsigned char header[32] = {};
    input.read(reinterpret_cast<char*>(header), sizeof header);
    if (format == "Png" && input.gcount() >= 25 && header[12] == 'I' && header[13] == 'H' && header[14] == 'D' && header[15] == 'R')
        return header[24];
    return 8;
}

std::string profileDescription(cmsHPROFILE profile)
{
    char text[256] = {};
    if (cmsGetProfileInfoASCII(profile, cmsInfoDescription, "en", "US", text, sizeof text) == 0) return {};
    return text;
}

std::uint32_t bigEndian(const std::string& data, std::size_t at)
{
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 2])) << 8) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 3]));
}

std::uint32_t littleEndian(const std::string& data, std::size_t at)
{
    return static_cast<std::uint32_t>(static_cast<unsigned char>(data[at])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[at + 3])) << 24);
}

struct Header {
    std::string format;  // WVista spelling
    int width = 0, height = 0;
    int orientation = 1; // EXIF orientation of a JPEG; other formats leave it to their decoder
};

// EXIF Orientation (tag 0x0112) from an APP1 payload that starts with "Exif\0\0", or 1.
int exifOrientation(const std::string& payload)
{
    if (payload.size() < 14 || payload.compare(0, 6, std::string("Exif\0\0", 6)) != 0) return 1;
    const std::string tiff = payload.substr(6);
    const bool little = tiff[0] == 'I';
    const auto read16 = [&](std::size_t at) -> unsigned {
        if (at + 2 > tiff.size()) return 0;
        const unsigned a = static_cast<unsigned char>(tiff[at]), b = static_cast<unsigned char>(tiff[at + 1]);
        return little ? a | (b << 8) : (a << 8) | b;
    };
    const std::size_t ifd = little ? littleEndian(tiff, 4) : bigEndian(tiff, 4);
    const unsigned count = read16(ifd);
    for (unsigned i = 0; i < count; ++i) {
        const std::size_t entry = ifd + 2 + 12 * static_cast<std::size_t>(i);
        if (entry + 12 > tiff.size()) break;
        if (read16(entry) != 0x0112) continue;
        const unsigned value = read16(entry + 8);
        return value >= 1 && value <= 8 ? static_cast<int>(value) : 1;
    }
    return 1;
}

// Walks the JPEG markers up to the frame header, skipping over segments without reading them.
std::optional<Header> jpegHeader(std::ifstream& input)
{
    Header header;
    header.format = "Jpeg";
    bool exifSeen = false;
    input.seekg(2);
    for (int segment = 0; segment < 4096; ++segment) {
        if (input.get() != 0xff) return std::nullopt;
        int code = input.get();
        while (code == 0xff) code = input.get();
        if (code == EOF || code == 0xd9 || code == 0xda) return std::nullopt;
        if (code == 0x01 || (code >= 0xd0 && code <= 0xd8)) continue;
        unsigned char size[2];
        if (!input.read(reinterpret_cast<char*>(size), 2)) return std::nullopt;
        const unsigned length = (static_cast<unsigned>(size[0]) << 8) | size[1];
        if (length < 2) return std::nullopt;
        if (code >= 0xc0 && code <= 0xcf && code != 0xc4 && code != 0xc8 && code != 0xcc) {
            unsigned char frame[5];
            if (length < 7 || !input.read(reinterpret_cast<char*>(frame), 5)) return std::nullopt;
            header.height = (frame[1] << 8) | frame[2];
            header.width = (frame[3] << 8) | frame[4];
            if (header.width == 0 || header.height == 0) return std::nullopt;
            return header;
        }
        if (code == 0xe1 && !exifSeen) {
            std::string payload(length - 2, '\0');
            if (!input.read(payload.data(), static_cast<std::streamsize>(payload.size()))) return std::nullopt;
            if (payload.compare(0, 6, std::string("Exif\0\0", 6)) == 0) {
                exifSeen = true;
                header.orientation = exifOrientation(payload);
            }
            continue;
        }
        input.seekg(length - 2, std::ios::cur);
    }
    return std::nullopt;
}

// An SVG length in CSS pixels, or 0 for a missing, percentage or unparsable one.
double svgLength(const std::string& text)
{
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !(value > 0)) return 0;
    std::string unit(end);
    while (!unit.empty() && std::isspace(static_cast<unsigned char>(unit.back()))) unit.pop_back();
    if (unit.empty() || unit == "px") return value;
    // librsvg's default resolution, which gdk-pixbuf renders at, is 90 DPI.
    constexpr double Dpi = 90;
    if (unit == "pt") return value * Dpi / 72;
    if (unit == "pc") return value * Dpi / 6;
    if (unit == "in") return value * Dpi;
    if (unit == "cm") return value * Dpi / 2.54;
    if (unit == "mm") return value * Dpi / 25.4;
    if (unit == "em") return value * 16;
    if (unit == "ex") return value * 8;
    return 0;
}

// Size of an uncompressed SVG from the width, height and viewBox of its root element, as librsvg sizes it.
std::optional<Header> svgHeader(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    std::string data(256 * 1024, '\0');
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<std::size_t>(input.gcount()));
    std::size_t at = 0;
    for (;;) {
        at = data.find("<svg", at);
        if (at == std::string::npos || at + 4 >= data.size()) return std::nullopt;
        const char next = data[at + 4];
        if (std::isspace(static_cast<unsigned char>(next)) || next == '>' || next == '/') break;
        at += 4;
    }
    const auto close = data.find('>', at);
    if (close == std::string::npos) return std::nullopt;
    const std::string tag = data.substr(at + 4, close - at - 4);
    const auto attribute = [&](const std::string& name) -> std::string {
        for (std::size_t from = 0;;) {
            const auto found = tag.find(name, from);
            if (found == std::string::npos) return {};
            from = found + name.size();
            // Whole attribute names only: "width" must not match "stroke-width".
            if (found > 0 && !std::isspace(static_cast<unsigned char>(tag[found - 1]))) continue;
            auto equals = from;
            while (equals < tag.size() && std::isspace(static_cast<unsigned char>(tag[equals]))) ++equals;
            if (equals >= tag.size() || tag[equals] != '=') continue;
            auto quote = equals + 1;
            while (quote < tag.size() && std::isspace(static_cast<unsigned char>(tag[quote]))) ++quote;
            if (quote >= tag.size() || (tag[quote] != '"' && tag[quote] != '\'')) continue;
            const auto end = tag.find(tag[quote], quote + 1);
            if (end == std::string::npos) return {};
            return tag.substr(quote + 1, end - quote - 1);
        }
    };
    double width = svgLength(attribute("width")), height = svgLength(attribute("height"));
    double boxWidth = 0, boxHeight = 0;
    {
        auto box = attribute("viewBox");
        for (auto& c : box) if (c == ',') c = ' ';
        double x = 0, y = 0;
        if (std::sscanf(box.c_str(), "%lf %lf %lf %lf", &x, &y, &boxWidth, &boxHeight) != 4 || boxWidth <= 0 || boxHeight <= 0)
            boxWidth = boxHeight = 0;
    }
    if (boxWidth > 0) {
        if (width <= 0 && height <= 0) {
            width = boxWidth;
            height = boxHeight;
        } else if (width <= 0) width = height * boxWidth / boxHeight;
        else if (height <= 0) height = width * boxHeight / boxWidth;
    }
    if (width <= 0 || height <= 0 || width > 1e6 || height > 1e6) return std::nullopt;
    Header header;
    header.format = "Svg";
    header.width = std::max(1, static_cast<int>(std::lround(width)));
    header.height = std::max(1, static_cast<int>(std::lround(height)));
    return header;
}

// Reads `size` bytes at `offset`, or fewer at the end of the file.
std::string readAt(std::ifstream& input, std::uint64_t offset, std::size_t size)
{
    input.clear();
    input.seekg(static_cast<std::streamoff>(offset));
    std::string data(size, '\0');
    input.read(data.data(), static_cast<std::streamsize>(size));
    data.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, input.gcount())));
    return data;
}

// TIFF IFD0 ImageWidth and ImageLength; orientation is left to the decoder, as for the other non-JPEG formats.
std::optional<Header> tiffHeader(std::ifstream& input)
{
    const auto head = readAt(input, 0, 8);
    if (head.size() < 8) return std::nullopt;
    const bool little = head[0] == 'I';
    const auto u16 = [little](const std::string& d, std::size_t at) -> std::uint32_t {
        const unsigned a = static_cast<unsigned char>(d[at]), b = static_cast<unsigned char>(d[at + 1]);
        return little ? a | (b << 8) : (a << 8) | b;
    };
    const auto u32 = [little](const std::string& d, std::size_t at) { return little ? littleEndian(d, at) : bigEndian(d, at); };
    const auto ifd = readAt(input, u32(head, 4), 2 + 12 * 64);
    if (ifd.size() < 2) return std::nullopt;
    const auto count = std::min<std::size_t>(u16(ifd, 0), (ifd.size() - 2) / 12);
    Header header;
    header.format = "Tiff";
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t entry = 2 + 12 * i;
        const auto tag = u16(ifd, entry), type = u16(ifd, entry + 2);
        if (tag != 256 && tag != 257) continue;
        const auto value = type == 3 ? u16(ifd, entry + 8) : type == 4 ? u32(ifd, entry + 8) : 0;
        (tag == 256 ? header.width : header.height) = static_cast<int>(std::min<std::uint32_t>(value, 0x7fffffff));
    }
    if (header.width <= 0 || header.height <= 0) return std::nullopt;
    return header;
}

// HEIF / AVIF: the primary item's ispe property, turned by its irot as libheif reports the size.
std::optional<Header> heifHeader(std::ifstream& input, const std::string& brand, const std::string& path)
{
    const auto data = readAt(input, 0, 1024 * 1024);
    // Boxes in [from, to): calls visit(type, payloadStart, payloadEnd) for each.
    const auto boxes = [&](std::size_t from, std::size_t to, const auto& visit) {
        while (from + 8 <= to) {
            std::uint64_t size = bigEndian(data, from);
            std::size_t headerSize = 8;
            if (size == 1) {
                if (from + 16 > to) return;
                size = (static_cast<std::uint64_t>(bigEndian(data, from + 8)) << 32) | bigEndian(data, from + 12);
                headerSize = 16;
            } else if (size == 0) size = to - from;
            if (size < headerSize || from + size > to) return;
            visit(data.substr(from + 4, 4), from + headerSize, static_cast<std::size_t>(from + size));
            from += static_cast<std::size_t>(size);
        }
    };
    std::size_t metaStart = 0, metaEnd = 0;
    boxes(0, data.size(), [&](const std::string& type, std::size_t start, std::size_t end) {
        if (type == "meta" && !metaEnd) { metaStart = start + 4; metaEnd = end; }
    });
    if (!metaEnd) return std::nullopt;
    std::uint32_t primary = 0;
    std::vector<std::pair<std::string, std::size_t>> properties; // type, payload start
    std::vector<unsigned> associated;                              // 1-based property indices of the primary item
    std::size_t ipmaStart = 0, ipmaEnd = 0;
    boxes(metaStart, metaEnd, [&](const std::string& type, std::size_t start, std::size_t end) {
        if (type == "pitm" && end >= start + 6) {
            const unsigned version = static_cast<unsigned char>(data[start]);
            primary = version == 0 ? (static_cast<unsigned char>(data[start + 4]) << 8) | static_cast<unsigned char>(data[start + 5])
                                   : (end >= start + 8 ? bigEndian(data, start + 4) : 0);
        } else if (type == "iprp") {
            boxes(start, end, [&](const std::string& inner, std::size_t innerStart, std::size_t innerEnd) {
                if (inner == "ipco")
                    boxes(innerStart, innerEnd, [&](const std::string& property, std::size_t at, std::size_t) {
                        properties.emplace_back(property, at);
                    });
                else if (inner == "ipma") { ipmaStart = innerStart; ipmaEnd = innerEnd; }
            });
        }
    });
    if (ipmaEnd && ipmaStart + 8 <= ipmaEnd) {
        const unsigned version = static_cast<unsigned char>(data[ipmaStart]);
        const bool wide = static_cast<unsigned char>(data[ipmaStart + 3]) & 1;
        std::size_t at = ipmaStart + 4;
        const auto entries = bigEndian(data, at);
        at += 4;
        for (std::uint32_t i = 0; i < entries && at < ipmaEnd; ++i) {
            std::uint32_t item = 0;
            if (version < 1) { item = (static_cast<unsigned char>(data[at]) << 8) | static_cast<unsigned char>(data[at + 1]); at += 2; }
            else { item = bigEndian(data, at); at += 4; }
            const unsigned count = static_cast<unsigned char>(data[at++]);
            for (unsigned j = 0; j < count && at < ipmaEnd; ++j) {
                unsigned index = static_cast<unsigned char>(data[at++]);
                if (wide) index = ((index & 0x7f) << 8) | static_cast<unsigned char>(data[at++]);
                else index &= 0x7f;
                if (item == primary) associated.push_back(index);
            }
        }
    }
    Header header;
    const auto extension = lowerExtension(path);
    header.format = brand.rfind("avi", 0) == 0 || extension == ".avif" ? "Avif" : extension == ".heif" ? "Heif" : "Heic";
    int turns = 0;
    for (const auto index : associated) {
        if (index == 0 || index > properties.size()) continue;
        const auto& [type, at] = properties[index - 1];
        if (type == "ispe" && at + 12 <= data.size()) {
            header.width = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, at + 4), 0x7fffffff));
            header.height = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, at + 8), 0x7fffffff));
        } else if (type == "irot" && at < data.size()) turns = static_cast<unsigned char>(data[at]) & 3;
    }
    if (header.width <= 0 || header.height <= 0) return std::nullopt;
    if (turns & 1) std::swap(header.width, header.height);
    return header;
}

// JPEG XL SizeHeader from a bare codestream or the first jxlc / jxlp box of the container.
std::optional<Header> jxlHeader(std::ifstream& input)
{
    auto data = readAt(input, 0, 64 * 1024);
    std::size_t at = 0;
    if (data.compare(0, 12, std::string("\0\0\0\x0cJXL \r\n\x87\n", 12)) == 0) {
        bool found = false;
        for (std::size_t box = 12; box + 8 <= data.size() && !found;) {
            const std::uint64_t size = bigEndian(data, box);
            const auto type = data.substr(box + 4, 4);
            if (type == "jxlc") { at = box + 8; found = true; }
            else if (type == "jxlp") { at = box + 12; found = true; }
            else if (size < 8) return std::nullopt;
            else box += static_cast<std::size_t>(size);
        }
        if (!found) return std::nullopt;
    }
    if (at + 12 > data.size() || static_cast<unsigned char>(data[at]) != 0xff || static_cast<unsigned char>(data[at + 1]) != 0x0a)
        return std::nullopt;
    std::size_t bit = (at + 2) * 8;
    const auto bits = [&](int n) {
        std::uint32_t value = 0;
        for (int i = 0; i < n; ++i, ++bit)
            value |= static_cast<std::uint32_t>((static_cast<unsigned char>(data[bit / 8]) >> (bit % 8)) & 1) << i;
        return value;
    };
    const auto large = [&] {
        static constexpr int widths[] = {9, 13, 18, 30};
        return 1 + bits(widths[bits(2)]);
    };
    const bool small = bits(1);
    const std::uint32_t height = small ? (bits(5) + 1) * 8 : large();
    const auto ratio = bits(3);
    static constexpr std::uint32_t ratios[][2] = {{1, 1}, {12, 10}, {4, 3}, {3, 2}, {16, 9}, {5, 4}, {2, 1}};
    const std::uint32_t width = ratio ? static_cast<std::uint32_t>(static_cast<std::uint64_t>(height) * ratios[ratio - 1][0] / ratios[ratio - 1][1])
                                      : small ? (bits(5) + 1) * 8 : large();
    Header header;
    header.format = "Jxl";
    header.width = static_cast<int>(std::min<std::uint32_t>(width, 0x7fffffff));
    header.height = static_cast<int>(std::min<std::uint32_t>(height, 0x7fffffff));
    return header;
}

// OpenEXR dataWindow attribute.
std::optional<Header> exrHeader(std::ifstream& input)
{
    const auto data = readAt(input, 0, 64 * 1024);
    for (std::size_t at = 8; at < data.size();) {
        const auto nameEnd = data.find('\0', at);
        if (nameEnd == std::string::npos || nameEnd == at) return std::nullopt;
        const auto typeEnd = data.find('\0', nameEnd + 1);
        if (typeEnd == std::string::npos || typeEnd + 5 > data.size()) return std::nullopt;
        const auto size = littleEndian(data, typeEnd + 1);
        const auto value = typeEnd + 5;
        if (data.compare(at, nameEnd - at, "dataWindow") == 0 && size == 16 && value + 16 <= data.size()) {
            const auto coordinate = [&](std::size_t i) { return static_cast<std::int32_t>(littleEndian(data, value + 4 * i)); };
            Header header;
            header.format = "Openexr";
            header.width = static_cast<int>(static_cast<std::int64_t>(coordinate(2)) - coordinate(0) + 1);
            header.height = static_cast<int>(static_cast<std::int64_t>(coordinate(3)) - coordinate(1) + 1);
            if (header.width <= 0 || header.height <= 0) return std::nullopt;
            return header;
        }
        at = value + size;
    }
    return std::nullopt;
}

// Radiance RGBE: the resolution line after the blank line that ends the header ("-Y 480 +X 640").
std::optional<Header> radianceHeader(std::ifstream& input)
{
    const auto data = readAt(input, 0, 64 * 1024);
    const auto blank = data.find("\n\n");
    if (blank == std::string::npos) return std::nullopt;
    char first[3] = {}, second[3] = {};
    long a = 0, b = 0;
    if (std::sscanf(data.c_str() + blank + 2, "%2s %ld %2s %ld", first, &a, second, &b) != 4) return std::nullopt;
    Header header;
    header.format = "Hdr";
    const bool rowsFirst = first[1] == 'Y';
    header.width = static_cast<int>(rowsFirst ? b : a);
    header.height = static_cast<int>(rowsFirst ? a : b);
    if (header.width <= 0 || header.height <= 0) return std::nullopt;
    return header;
}

// XPM: the "<width> <height> <colors> <chars per pixel>" values string.
std::optional<Header> xpmHeader(std::ifstream& input)
{
    const auto data = readAt(input, 0, 64 * 1024);
    auto brace = data.find('{');
    if (brace == std::string::npos) return std::nullopt;
    const auto quote = data.find('"', brace);
    if (quote == std::string::npos) return std::nullopt;
    int width = 0, height = 0;
    if (std::sscanf(data.c_str() + quote + 1, "%d %d", &width, &height) != 2 || width <= 0 || height <= 0) return std::nullopt;
    Header header;
    header.format = "Xpm";
    header.width = width;
    header.height = height;
    return header;
}

// ICO / CUR: the largest image in the directory (a 0 byte means 256).
std::optional<Header> icoHeader(std::ifstream& input)
{
    const auto data = readAt(input, 0, 6 + 16 * 256);
    if (data.size() < 22) return std::nullopt;
    const unsigned count = static_cast<unsigned char>(data[4]) | (static_cast<unsigned char>(data[5]) << 8);
    Header header;
    header.format = "Ico";
    for (unsigned i = 0; i < count && 6 + 16 * (i + 1) <= data.size(); ++i) {
        const auto side = [&](std::size_t at) { const int v = static_cast<unsigned char>(data[at]); return v ? v : 256; };
        const int width = side(6 + 16 * i), height = side(7 + 16 * i);
        if (static_cast<long>(width) * height > static_cast<long>(header.width) * header.height) {
            header.width = width;
            header.height = height;
        }
    }
    if (header.width <= 0) return std::nullopt;
    return header;
}

// Truevision TGA, which has no signature: a plausible 18-byte header in a .tga file.
std::optional<Header> tgaHeader(const std::string& data)
{
    if (data.size() < 18) return std::nullopt;
    const int colorMap = static_cast<unsigned char>(data[1]), type = static_cast<unsigned char>(data[2]);
    if (colorMap > 1 || !(type == 1 || type == 2 || type == 3 || type == 9 || type == 10 || type == 11)) return std::nullopt;
    Header header;
    header.format = "Tga";
    header.width = static_cast<unsigned char>(data[12]) | (static_cast<unsigned char>(data[13]) << 8);
    header.height = static_cast<unsigned char>(data[14]) | (static_cast<unsigned char>(data[15]) << 8);
    if (header.width <= 0 || header.height <= 0) return std::nullopt;
    return header;
}

// Format and stored size from the header of every format XIPV lists (JPEG, PNG, GIF, BMP, WebP, TIFF, HEIF/AVIF,
// JPEG XL, OpenEXR, Radiance, QOI, TGA, ICO, XPM, SVG), or std::nullopt for anything else. gdk-pixbuf built on glycin (Ubuntu 26.04) decodes the whole image to answer
// gdk_pixbuf_get_file_info, which on a 24 megapixel photo costs as much as the decode itself.
std::optional<Header> readHeader(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    std::string data(30, '\0');
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<std::size_t>(input.gcount()));
    Header header;
    const auto le16 = [&](std::size_t at) {
        return static_cast<int>(static_cast<unsigned char>(data[at]) | (static_cast<unsigned char>(data[at + 1]) << 8));
    };
    if (data.size() >= 3 && data.compare(0, 3, "\xff\xd8\xff") == 0) {
        input.clear();
        return jpegHeader(input);
    }
    if (data.size() >= 24 && data.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0 && data.compare(12, 4, "IHDR") == 0) {
        header.format = "Png";
        header.width = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, 16), 0x7fffffff));
        header.height = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, 20), 0x7fffffff));
    } else if (data.size() >= 10 && (data.compare(0, 6, "GIF87a") == 0 || data.compare(0, 6, "GIF89a") == 0)) {
        header.format = "Gif";
        header.width = le16(6);
        header.height = le16(8);
    } else if (data.size() >= 26 && data.compare(0, 2, "BM") == 0) {
        header.format = "Bmp";
        if (littleEndian(data, 14) == 12) {
            header.width = le16(18);
            header.height = le16(20);
        } else {
            header.width = std::abs(static_cast<int>(littleEndian(data, 18)));
            header.height = std::abs(static_cast<int>(littleEndian(data, 22)));
        }
    } else if (data.size() >= 30 && data.compare(0, 4, "RIFF") == 0 && data.compare(8, 4, "WEBP") == 0) {
        header.format = "WebP";
        const auto byte = [&](std::size_t at) { return static_cast<int>(static_cast<unsigned char>(data[at])); };
        if (data.compare(12, 4, "VP8 ") == 0) {
            header.width = le16(26) & 0x3fff;
            header.height = le16(28) & 0x3fff;
        } else if (data.compare(12, 4, "VP8L") == 0) {
            header.width = 1 + (byte(21) | ((byte(22) & 0x3f) << 8));
            header.height = 1 + ((byte(22) >> 6) | (byte(23) << 2) | ((byte(24) & 0x0f) << 10));
        } else if (data.compare(12, 4, "VP8X") == 0) {
            header.width = 1 + (byte(24) | (byte(25) << 8) | (byte(26) << 16));
            header.height = 1 + (byte(27) | (byte(28) << 8) | (byte(29) << 16));
        }
    }
    const auto other = [&]() -> std::optional<Header> {
        const auto extension = lowerExtension(path);
        if (data.size() >= 4 && (data.compare(0, 4, std::string("II*\0", 4)) == 0 || data.compare(0, 4, std::string("MM\0*", 4)) == 0))
            return tiffHeader(input);
        if (data.size() >= 12 && data.compare(4, 4, "ftyp") == 0) {
            const auto brand = data.substr(8, 4);
            static const char* const heif[] = {"heic", "heix", "heim", "heis", "hevc", "hevx", "mif1", "msf1", "avif", "avis"};
            if (std::find(std::begin(heif), std::end(heif), brand) != std::end(heif)) return heifHeader(input, brand, path);
            return std::nullopt;
        }
        if (data.size() >= 12 && data.compare(0, 4, "qoif") == 0) {
            Header qoi;
            qoi.format = "Qoi";
            qoi.width = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, 4), 0x7fffffff));
            qoi.height = static_cast<int>(std::min<std::uint32_t>(bigEndian(data, 8), 0x7fffffff));
            return qoi;
        }
        if ((data.size() >= 2 && data.compare(0, 2, "\xff\x0a") == 0) ||
            (data.size() >= 12 && data.compare(0, 12, std::string("\0\0\0\x0cJXL \r\n\x87\n", 12)) == 0))
            return jxlHeader(input);
        if (data.size() >= 4 && data.compare(0, 4, "\x76\x2f\x31\x01") == 0) return exrHeader(input);
        if (data.compare(0, 10, "#?RADIANCE") == 0 || data.compare(0, 6, "#?RGBE") == 0) return radianceHeader(input);
        if (data.compare(0, 9, "/* XPM */") == 0) return xpmHeader(input);
        if (data.size() >= 6 && data.compare(0, 4, std::string("\0\0\1\0", 4)) == 0 && (extension == ".ico")) return icoHeader(input);
        if (data.size() >= 6 && data.compare(0, 4, std::string("\0\0\2\0", 4)) == 0 && extension == ".cur") return icoHeader(input);
        if (extension == ".tga") return tgaHeader(data);
        if (extension == ".svg") return svgHeader(path);
        return std::nullopt;
    };
    if (header.format.empty()) {
        auto found = other();
        if (!found || found->width <= 0 || found->height <= 0) return std::nullopt;
        return found;
    }
    if (header.format.empty() || header.width <= 0 || header.height <= 0) return std::nullopt;
    return header;
}

struct JpegError {
    jpeg_error_mgr manager;
    std::jmp_buf jump;
};

[[noreturn]] void jpegFail(j_common_ptr info)
{
    std::longjmp(reinterpret_cast<JpegError*>(info->err)->jump, 1);
}

void jpegQuiet(j_common_ptr, int) {}

/*
 * Decodes a JPEG in process with libjpeg-turbo, stopping its DCT at the smallest 1/1, 1/2, 1/4 or 1/8 size that
 * still covers the preview box, as gdk-pixbuf's own JPEG loader did before glycin and as WIC does for WinIPV.
 * Returns nullptr for CMYK or damaged files, which then go to gdk-pixbuf, and when cancelled. Only plain C state
 * lives between setjmp and longjmp.
 */
GdkPixbuf* decodeJpeg(const std::string& path, int boxWidth, int boxHeight, bool actualSize, int orientation,
                      const CancelToken* cancel)
{
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return nullptr;
    jpeg_decompress_struct info;
    JpegError error;
    info.err = jpeg_std_error(&error.manager);
    error.manager.error_exit = jpegFail;
    error.manager.emit_message = jpegQuiet;
    GdkPixbuf* volatile pixbuf = nullptr;
    if (setjmp(error.jump)) {
        jpeg_destroy_decompress(&info);
        std::fclose(file);
        if (pixbuf) g_object_unref(pixbuf);
        return nullptr;
    }
    jpeg_create_decompress(&info);
    jpeg_stdio_src(&info, file);
    jpeg_read_header(&info, TRUE);
    if (info.jpeg_color_space == JCS_CMYK || info.jpeg_color_space == JCS_YCCK) jpegFail(reinterpret_cast<j_common_ptr>(&info));
    info.out_color_space = JCS_RGB;
    if (!actualSize) {
        // The box is in display orientation; the decoder works on the stored pixels.
        const bool turned = orientation >= 5 && orientation <= 8;
        const double width = turned ? boxHeight : boxWidth, height = turned ? boxWidth : boxHeight;
        unsigned denominator = 1;
        while (denominator < 8 && (info.image_width >= 2.0 * denominator * width || info.image_height >= 2.0 * denominator * height))
            denominator *= 2;
        info.scale_num = 1;
        info.scale_denom = denominator;
    }
    jpeg_start_decompress(&info);
    if (info.output_components != 3) jpegFail(reinterpret_cast<j_common_ptr>(&info));
    GdkPixbuf* made = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, static_cast<int>(info.output_width),
                                     static_cast<int>(info.output_height));
    if (!made) jpegFail(reinterpret_cast<j_common_ptr>(&info));
    pixbuf = made;
    guchar* pixels = gdk_pixbuf_get_pixels(made);
    const auto stride = static_cast<std::size_t>(gdk_pixbuf_get_rowstride(made));
    while (info.output_scanline < info.output_height) {
        if (cancel && info.output_scanline % 64 == 0 && cancel->cancelled()) jpegFail(reinterpret_cast<j_common_ptr>(&info));
        JSAMPROW row = pixels + info.output_scanline * stride;
        jpeg_read_scanlines(&info, &row, 1);
    }
    jpeg_finish_decompress(&info);
    jpeg_destroy_decompress(&info);
    std::fclose(file);
    return made;
}

std::string fromBase64(const std::string& encoded)
{
    gsize size = 0;
    guchar* data = g_base64_decode(encoded.c_str(), &size);
    std::string bytes(reinterpret_cast<const char*>(data), size);
    g_free(data);
    return bytes;
}

// Raw ICC profile embedded in a JPEG (APP2 ICC_PROFILE), PNG (iCCP) or WebP (ICCP) file, or "" when absent.
std::string embeddedProfile(const std::string& path)
{
    std::ifstream input(path, std::ios::binary);
    std::string data;
    data.resize(1024 * 1024);
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<std::size_t>(input.gcount()));
    if (data.size() > 4 && static_cast<unsigned char>(data[0]) == 0xff && static_cast<unsigned char>(data[1]) == 0xd8) {
        std::string profile;
        std::size_t at = 2;
        while (at + 4 <= data.size() && static_cast<unsigned char>(data[at]) == 0xff) {
            const unsigned marker = static_cast<unsigned char>(data[at + 1]);
            if (marker == 0xda || marker == 0xd9) break;
            const std::size_t length = (static_cast<unsigned char>(data[at + 2]) << 8) | static_cast<unsigned char>(data[at + 3]);
            if (length < 2 || at + 2 + length > data.size()) break;
            if (marker == 0xe2 && length > 16 && data.compare(at + 4, 12, std::string("ICC_PROFILE\0", 12)) == 0)
                profile += data.substr(at + 18, length - 16);
            at += 2 + length;
        }
        return profile;
    }
    if (data.size() > 8 && data.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) {
        for (std::size_t at = 8; at + 12 <= data.size();) {
            const std::size_t length = bigEndian(data, at);
            if (at + 12 + length > data.size()) break;
            const auto type = data.substr(at + 4, 4);
            if (type == "IDAT") break;
            if (type == "iCCP") {
                const auto chunk = data.substr(at + 8, length);
                const auto nameEnd = chunk.find('\0');
                if (nameEnd == std::string::npos || nameEnd + 2 > chunk.size()) break;
                std::string profile(4 * 1024 * 1024, '\0');
                uLongf size = profile.size();
                if (uncompress(reinterpret_cast<Bytef*>(profile.data()), &size,
                               reinterpret_cast<const Bytef*>(chunk.data() + nameEnd + 2), chunk.size() - nameEnd - 2) != Z_OK)
                    break;
                profile.resize(size);
                return profile;
            }
            at += 12 + length;
        }
        return {};
    }
    if (data.size() > 12 && data.compare(0, 4, "RIFF") == 0 && data.compare(8, 4, "WEBP") == 0) {
        for (std::size_t at = 12; at + 8 <= data.size();) {
            const std::size_t length = littleEndian(data, at + 4);
            if (data.compare(at, 4, "ICCP") == 0) return at + 8 + length <= data.size() ? data.substr(at + 8, length) : "";
            at += 8 + length + (length & 1);
        }
    }
    return {};
}

std::string describeProfile(const std::string& profile)
{
    if (profile.empty()) return {};
    cmsHPROFILE handle = cmsOpenProfileFromMem(profile.data(), static_cast<cmsUInt32Number>(profile.size()));
    if (!handle) return {};
    auto description = profileDescription(handle);
    cmsCloseProfile(handle);
    return description.empty() ? "Embedded profile" : description;
}

// Converts the pixels from an ICC profile to sRGB in place; returns the description, or "" without a usable profile.
std::string convertToSrgb(GdkPixbuf* pixbuf, const std::string& profile)
{
    if (profile.empty()) return {};
    std::string description;
    cmsHPROFILE input = cmsOpenProfileFromMem(profile.data(), static_cast<cmsUInt32Number>(profile.size()));
    if (!input) return {};
    if (cmsGetColorSpace(input) == cmsSigRgbData) {
        description = profileDescription(input);
        if (description.empty()) description = "Embedded profile";
        cmsHPROFILE output = cmsCreate_sRGBProfile();
        const bool alpha = gdk_pixbuf_get_has_alpha(pixbuf);
        const auto format = alpha ? TYPE_RGBA_8 : TYPE_RGB_8;
        cmsHTRANSFORM transform = cmsCreateTransform(input, format, output, format, INTENT_PERCEPTUAL,
                                                     alpha ? cmsFLAGS_COPY_ALPHA : 0);
        if (transform) {
            guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);
            const int stride = gdk_pixbuf_get_rowstride(pixbuf);
            const int width = gdk_pixbuf_get_width(pixbuf);
            for (int y = 0; y < gdk_pixbuf_get_height(pixbuf); ++y)
                cmsDoTransform(transform, pixels + static_cast<std::size_t>(y) * stride, pixels + static_cast<std::size_t>(y) * stride,
                               static_cast<cmsUInt32Number>(width));
            cmsDeleteTransform(transform);
        } else description.clear();
        cmsCloseProfile(output);
    }
    cmsCloseProfile(input);
    return description;
}
} // namespace

std::optional<ImageInfo> probeImage(const std::string& path)
{
    ImageInfo info;
    if (const auto header = readHeader(path)) {
        info.format = header->format;
        info.width = header->width;
        info.height = header->height;
        info.depth = storedDepth(path, info.format);
        return info;
    }
    GdkPixbufFormat* format = gdk_pixbuf_get_file_info(path.c_str(), &info.width, &info.height);
    if (!format) return std::nullopt;
    gchar* name = gdk_pixbuf_format_get_name(format);
    info.format = formatName(name ? name : "", path);
    g_free(name);
    info.depth = storedDepth(path, info.format);
    return info;
}

std::shared_ptr<const ImageFrame> ImageLoader::load(const std::string& path, int width, int height, bool actualSize,
                                                    const CancelToken* cancel)
{
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) throw std::runtime_error("The selected file no longer exists.");
    const auto key = path + "|" + std::to_string(info.st_size) + "|" + std::to_string(info.st_mtim.tv_sec) + "." +
                     std::to_string(info.st_mtim.tv_nsec) + "|" + std::to_string(width) + "|" + std::to_string(height) + "|" +
                     (actualSize ? "1" : "0");
    if (cancel) cancel->check();
    if (auto cached = find(key)) return cached;
    std::lock_guard<std::mutex> gate(gate_);
    if (auto ready = find(key)) return ready;
    if (cancel) cancel->check();
    auto frame = decode(path, width, height, actualSize, cancel);
    if (cancel) cancel->check();
    const auto bytes = static_cast<std::size_t>(frame->pixelWidth) * frame->pixelHeight * 4;
    std::lock_guard<std::mutex> lock(cacheLock_);
    if (bytes <= CacheBudget) {
        cache_.push_front({key, frame, bytes});
        cachedBytes_ += bytes;
        while (cache_.size() > 3 || cachedBytes_ > CacheBudget) {
            cachedBytes_ -= cache_.back().bytes;
            cache_.pop_back();
        }
    }
    return frame;
}

std::shared_ptr<const ImageFrame> ImageLoader::find(const std::string& key)
{
    std::lock_guard<std::mutex> lock(cacheLock_);
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
        if (it->key != key) continue;
        cache_.splice(cache_.begin(), cache_, it);
        return cache_.front().frame;
    }
    return nullptr;
}

void ImageLoader::clear()
{
    std::lock_guard<std::mutex> lock(cacheLock_);
    cache_.clear();
    cachedBytes_ = 0;
}

int ImageLoader::decodeCount() const
{
    std::lock_guard<std::mutex> lock(cacheLock_);
    return decodeCount_;
}

std::shared_ptr<const ImageFrame> ImageLoader::decode(const std::string& path, int width, int height, bool actualSize,
                                                      const CancelToken* cancel)
{
    width = std::clamp(width, 128, 4096);
    height = std::clamp(height, 128, 4096);
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) throw std::runtime_error("The selected file no longer exists.");
    int originalWidth = 0, originalHeight = 0;
    std::string formatText;
    const auto header = readHeader(path);
    if (header) {
        formatText = header->format;
        originalWidth = header->width;
        originalHeight = header->height;
    } else {
        GdkPixbufFormat* format = gdk_pixbuf_get_file_info(path.c_str(), &originalWidth, &originalHeight);
        if (!format) throw std::runtime_error("No installed image decoder supports this file (" + lowerExtension(path) + ").");
        gchar* loaderName = gdk_pixbuf_format_get_name(format);
        formatText = formatName(loaderName ? loaderName : "", path);
        g_free(loaderName);
    }
    const auto pixels = static_cast<long long>(originalWidth) * originalHeight;
    if (pixels > 100'000'000) throw std::runtime_error("Images above 100 megapixels are not supported in this first release.");
    if (actualSize && pixels > 24'000'000) throw std::runtime_error("1:1 display is limited to 24 megapixels. Use Fit for this image.");
    if (cancel) cancel->check();

    GError* error = nullptr;
    PixbufRef decoded;
    std::string iccProfile;
    const bool jpeg = header && header->format == "Jpeg";
    if (jpeg) {
        decoded.reset(decodeJpeg(path, width, height, actualSize, header->orientation, cancel));
        if (cancel) cancel->check();
        if (decoded.pixbuf) {
            // Read the way gdk-pixbuf's loader reports them, so orientation and color go through the same steps.
            gdk_pixbuf_set_option(decoded.pixbuf, "orientation", std::to_string(header->orientation).c_str());
            iccProfile = embeddedProfile(path);
        }
    }
    const bool inProcess = decoded.pixbuf != nullptr;
    if (!inProcess) {
        // A vector image renders straight at the preview size, enlarged as well as reduced.
        const bool vector = header && header->format == "Svg";
        const bool reduce = !actualSize && originalWidth > 0 && originalHeight > 0 &&
                            (vector || originalWidth > width || originalHeight > height);
        if (reduce) decoded.reset(gdk_pixbuf_new_from_file_at_scale(path.c_str(), width, height, TRUE, &error));
        else decoded.reset(gdk_pixbuf_new_from_file(path.c_str(), &error));
        if (!decoded.pixbuf) {
            // A recognized header is not proof that a decoder for the format is installed.
            if (header && !gdk_pixbuf_get_file_info(path.c_str(), nullptr, nullptr)) {
                if (error) g_error_free(error);
                throw std::runtime_error("No installed image decoder supports this file (" + lowerExtension(path) + ").");
            }
            throw std::runtime_error(throwIfError(error, "The image decoder returned no pixels."));
        }
        if (error) g_error_free(error);
        if (const char* icc = gdk_pixbuf_get_option(decoded.pixbuf, "icc-profile")) iccProfile = fromBase64(icc);
    }
    {
        std::lock_guard<std::mutex> lock(cacheLock_);
        ++decodeCount_;
    }
    if (cancel) cancel->check();

    const char* orientationText = gdk_pixbuf_get_option(decoded.pixbuf, "orientation");
    const int orientation = orientationText ? std::atoi(orientationText) : 1;
    // Rotation and scaling drop pixbuf options, so the embedded profile was kept above.
    PixbufRef oriented(gdk_pixbuf_apply_embedded_orientation(decoded.pixbuf));
    if (!oriented.pixbuf) throw std::runtime_error("The image could not be oriented.");
    if (orientation >= 5 && orientation <= 8) std::swap(originalWidth, originalHeight);
    // A rotated preview was decoded to the unrotated box, and a DCT-scaled JPEG is up to twice the box; bring it
    // inside the requested box. The DCT already did the coarse reduction, so bilinear is enough there.
    if (!actualSize) {
        const int w = gdk_pixbuf_get_width(oriented.pixbuf), h = gdk_pixbuf_get_height(oriented.pixbuf);
        if (w > width || h > height) {
            const double scale = std::min(static_cast<double>(width) / w, static_cast<double>(height) / h);
            oriented.reset(gdk_pixbuf_scale_simple(oriented.pixbuf, std::max(1, static_cast<int>(std::lround(w * scale))),
                                                   std::max(1, static_cast<int>(std::lround(h * scale))),
                                                   inProcess ? GDK_INTERP_BILINEAR : GDK_INTERP_HYPER));
            if (!oriented.pixbuf) throw std::runtime_error("The image could not be scaled.");
        }
    }
    if (cancel) cancel->check();
    // Older gdk-pixbuf loaders and the in-process JPEG decoder leave the pixels in the embedded profile's color
    // space; glycin-based gdk-pixbuf (2.44+) already converts to sRGB, so the file is only read for the description.
    const auto profile = iccProfile.empty() ? describeProfile(embeddedProfile(path)) : convertToSrgb(oriented.pixbuf, iccProfile);
    if (cancel) cancel->check();

    auto frame = std::make_shared<ImageFrame>();
    frame->format = formatText;
    frame->width = originalWidth;
    frame->height = originalHeight;
    frame->pixelWidth = gdk_pixbuf_get_width(oriented.pixbuf);
    frame->pixelHeight = gdk_pixbuf_get_height(oriented.pixbuf);
    frame->depth = storedDepth(path, frame->format);
    frame->colorDescription = profile.empty() ? "SDR -> sRGB" : profile + " -> sRGB (ICC)";
    frame->fileSize = static_cast<std::uintmax_t>(info.st_size);
    const bool alpha = gdk_pixbuf_get_has_alpha(oriented.pixbuf);
    if (gdk_pixbuf_get_bits_per_sample(oriented.pixbuf) != 8 || gdk_pixbuf_get_n_channels(oriented.pixbuf) != (alpha ? 4 : 3))
        throw std::runtime_error("The image decoder returned an unsupported pixel layout.");
    auto* owner = oriented.release();
    GBytes* bytes = g_bytes_new_with_free_func(gdk_pixbuf_read_pixels(owner), gdk_pixbuf_get_byte_length(owner),
                                               g_object_unref, owner);
    GdkTexture* texture = gdk_memory_texture_new(frame->pixelWidth, frame->pixelHeight,
                                                 alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, bytes,
                                                 static_cast<gsize>(gdk_pixbuf_get_rowstride(owner)));
    g_bytes_unref(bytes);
    frame->texture = std::shared_ptr<GdkTexture>(texture, [](GdkTexture* value) { g_object_unref(value); });
    return frame;
}
} // namespace xvista
