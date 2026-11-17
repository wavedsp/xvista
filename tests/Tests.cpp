#include "ImageLoader.h"
#include "Media.h"
#include "Metadata.h"
#include "Product.h"
#include "Settings.h"
#include "VideoPlayer.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gst/gst.h>
#include <lcms2.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>

namespace {
using namespace xvista;
using namespace std::chrono_literals;
int assertions = 0;

void require(bool condition, const std::string& message)
{
    ++assertions;
    if (!condition) throw std::runtime_error(message);
}

template<class F> void rejects(F action, const std::string& expected, const std::string& message)
{
    std::string error;
    try { action(); } catch (const std::exception& failure) { error = failure.what(); }
    require(!error.empty() && error.find(expected) != std::string::npos, message + " (got: " + error + ")");
}

// Iterates the default main context, which delivers GStreamer bus messages and video frames.
template<class F> void waitFor(F condition, const std::string& message, int milliseconds = 8000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline) {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        if (condition()) return;
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error(message);
}

void touch(const std::filesystem::path& path)
{
    std::ofstream(path) << "x";
}

void savePixbuf(const std::filesystem::path& path, int width, int height, const char* type, const char* key = nullptr,
                const char* value = nullptr)
{
    GdkPixbuf* pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
    gdk_pixbuf_fill(pixbuf, 0x3366ccff);
    GError* error = nullptr;
    const bool saved = key ? gdk_pixbuf_save(pixbuf, path.c_str(), type, &error, key, value, nullptr)
                           : gdk_pixbuf_save(pixbuf, path.c_str(), type, &error, nullptr);
    g_object_unref(pixbuf);
    if (!saved) {
        std::string message = error ? error->message : "save failed";
        if (error) g_error_free(error);
        throw std::runtime_error(message);
    }
}

// Inserts an EXIF APP1 segment with Orientation = 6 (rotate 90 degrees clockwise) after the JPEG SOI marker.
void addExifOrientation(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(input)), {});
    const std::string tiff("MM\0*\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01\0\x06\0\0\0\0\0\0", 26);
    const std::string payload = std::string("Exif\0\0", 6) + tiff;
    const auto length = payload.size() + 2;
    std::string segment = "\xff\xe1";
    segment += static_cast<char>(length >> 8);
    segment += static_cast<char>(length & 255);
    data.insert(2, segment + payload);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << data;
}

unsigned crc32(const std::string& data)
{
    unsigned crc = 0xffffffffu;
    for (unsigned char byte : data) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

std::string be32(unsigned value)
{
    return {static_cast<char>(value >> 24), static_cast<char>(value >> 16), static_cast<char>(value >> 8), static_cast<char>(value)};
}

// A PNG whose header announces width x height; the size limits must reject it before any pixel is decoded.
void hugePngHeader(const std::filesystem::path& path, unsigned width, unsigned height)
{
    const std::string ihdr = "IHDR" + be32(width) + be32(height) + std::string("\x08\x02\0\0\0", 5);
    const std::string idat = "IDAT" + std::string("\x78\x9c\x03\0\0\0\0\x01", 8);
    std::ofstream out(path, std::ios::binary);
    out << std::string("\x89PNG\r\n\x1a\n", 8) << be32(13) << ihdr << be32(crc32(ihdr)) << be32(8) << idat << be32(crc32(idat))
        << be32(0) << "IEND" << be32(crc32("IEND"));
}

void mediaTests(const std::filesystem::path& root)
{
    require(mediaKind("a/photo.JPG") == MediaKind::Image && mediaKind("b.heic") == MediaKind::Image, "image extensions");
    require(mediaKind("clip.MKV") == MediaKind::Video && mediaKind("c.mp4") == MediaKind::Video, "video extensions");
    require(!mediaKind("notes.txt") && !mediaKind("README"), "other extensions are not media");
    require(timeText(0) == "0:00" && timeText(65.9) == "1:05" && timeText(3725) == "1:02:05", "time text");
    require(timeText(-3) == "0:00" && timeText(NAN) == "0:00", "invalid time text");
    require(naturalCompare("img2.jpg", "img10.jpg") < 0 && naturalCompare("IMG10.jpg", "img2.jpg") > 0, "digit runs by value");
    require(naturalCompare("Apple", "banana") < 0 && naturalCompare("b", "A") > 0, "case-insensitive natural order");
    require(naturalCompare("a.jpg", "A.jpg") != 0, "ordinal tie-break keeps distinct names distinct");

    const auto folder = root / "media";
    std::filesystem::create_directories(folder / "sub10");
    std::filesystem::create_directories(folder / "Sub2");
    std::filesystem::create_directories(folder / ".hidden");
    for (const char* name : {"img10.jpg", "img2.png", "IMG1.webp", ".secret.jpg", "movie.mp4", "notes.txt"}) touch(folder / name);
    auto images = readFolder(folder, MediaKind::Image);
    require(images.entries.size() == 6, "parent, two folders and three images listed");
    require(images.entries[0].parent && images.entries[0].name == "..", "parent entry first");
    require(images.entries[1].name == "Sub2" && images.entries[2].name == "sub10", "folders in natural order");
    require(images.files.size() == 3 && std::filesystem::path(images.files[0]).filename() == "IMG1.webp" &&
                std::filesystem::path(images.files[2]).filename() == "img10.jpg",
            "image files in natural order");
    auto videos = readFolder(folder, MediaKind::Video);
    require(videos.files.size() == 1 && std::filesystem::path(videos.files[0]).filename() == "movie.mp4", "video folder view");
    CancelToken cancel;
    cancel.cancel();
    rejects([&] { readFolder(folder, MediaKind::Image, &cancel); }, "cancel", "cancelled folder read");
    rejects([&] { readFolder(folder / "missing", MediaKind::Image); }, "", "missing folder rejected");
}

void navigationTests()
{
    const std::vector<std::string> folder {"/p/img2.jpg", "/p/img10.jpg", "/p/img20.jpg"};
    require(resumeTarget(folder, std::nullopt) == folder[0], "nothing remembered selects the first file");
    require(resumeTarget(folder, std::string("/p/img10.jpg")) == folder[1], "remembered file is resumed");
    require(resumeTarget(folder, std::string("/p/img9.jpg")) == folder[1], "deleted file resumes its sort neighbour");
    require(resumeTarget(folder, std::string("/p/img30.jpg")) == folder[2], "deleted last file resumes the last file");
    require(!resumeTarget({}, std::string("/p/a.jpg")), "empty folder has no target");

    const std::vector<std::string> files {"a", "b", "c"};
    NavigationOrder order(7);
    require(order.next(files, "a", PlaybackMode::InOrder) == "b", "in order next");
    require(order.next(files, "c", PlaybackMode::InOrder) == "a", "manual next wraps");
    require(!order.next(files, "c", PlaybackMode::InOrder, true), "in order stops at the end of the folder");
    require(order.next(files, "c", PlaybackMode::ListLoop, true) == "a", "list loop wraps");
    require(!order.next(files, "b", PlaybackMode::SingleFile, true), "one file only stops");
    require(order.next(files, "b", PlaybackMode::RepeatOne, true) == "b", "one file loop repeats");
    require(order.previous(files, "a", PlaybackMode::InOrder) == "c", "previous wraps");

    NavigationOrder shuffle(11);
    shuffle.select("a");
    std::set<std::string> seen {"a"};
    std::vector<std::string> path {"a"};
    for (int i = 0; i < 2; ++i) {
        auto next = shuffle.next(files, path.back(), PlaybackMode::Shuffle);
        require(next && !seen.count(*next), "shuffle visits each file once per round");
        seen.insert(*next);
        path.push_back(*next);
    }
    require(seen.size() == 3, "shuffle covers the folder");
    require(shuffle.previous(files, path[2], PlaybackMode::Shuffle) == path[1], "shuffle previous walks history");
    require(shuffle.next(files, path[1], PlaybackMode::Shuffle) == path[2], "shuffle next replays history");

    NavigationOrder random(5);
    for (int i = 0; i < 20; ++i) require(random.next(files, "b", PlaybackMode::Random) != "b", "random avoids the current file");
}

void settingsTests(const std::filesystem::path& root)
{
    SettingsStore store(root / "settings");
    auto defaults = store.load();
    require(defaults.volume == 75 && defaults.mode == PlaybackMode::InOrder && defaults.hardwareDecoding &&
                defaults.sidebarWidth == 245 && !defaults.lastFile && defaults.sizing == ImageSizing::Auto,
            "WVista defaults");
    ViewerSettings settings;
    settings.lastFile = root / "x.jpg";
    settings.lastFolder = root.string();
    settings.kind = MediaKind::Video;
    settings.position = 12.5;
    settings.volume = 40;
    settings.muted = true;
    settings.theme = AppTheme::Dark;
    settings.accent = AccentScheme::Purple;
    settings.mode = PlaybackMode::Shuffle;
    settings.infoExpanded = true;
    settings.sizing = ImageSizing::Fit;
    settings.imageWindow = WindowPlacement {0, 0, 1000, 700, false};
    store.save(settings);
    auto loaded = store.load();
    require(loaded.lastFile == settings.lastFile && loaded.kind == MediaKind::Video && loaded.position == 12.5 &&
                loaded.volume == 40 && loaded.muted && loaded.theme == AppTheme::Dark &&
                loaded.accent == AccentScheme::Purple && loaded.mode == PlaybackMode::Shuffle && loaded.infoExpanded &&
                loaded.sizing == ImageSizing::Fit,
            "settings round trip");
    require(loaded.imageWindow && loaded.imageWindow->width == 1000 && !loaded.imageWindow->maximized && !loaded.videoWindow,
            "window placement round trip");
    std::ifstream input(store.path());
    auto document = nlohmann::json::parse(input);
    require(document["Kind"] == 1 && document["Accent"] == 3 && document["Mode"] == 3 && document.contains("LastFile"),
            "WVista settings keys and enum numbers");

    // Another window saved a video placement; saving image-only changes keeps it.
    auto other = store.load();
    other.videoWindow = WindowPlacement {0, 0, 1300, 800, true};
    store.save(other);
    std::set<MediaKind> changed {MediaKind::Image};
    settings.imageWindow = WindowPlacement {0, 0, 1100, 720, false};
    store.save(settings, &changed);
    loaded = store.load();
    require(loaded.videoWindow && loaded.videoWindow->width == 1300 && loaded.imageWindow->width == 1100,
            "unchanged window placement merged from disk");

    // Folder tabs and per-folder file memory.
    const auto pictures = root / "pictures", trips = root / "pictures" / "trips";
    std::filesystem::create_directories(trips);
    settings.imageTabs = {pictures.string(), "", (root / "gone").string()};
    settings.imageTab = 2;
    rememberFile(settings, MediaKind::Image, (pictures / "a.jpg").string());
    rememberFile(settings, MediaKind::Video, (trips / "v.mkv").string(), 33.5);
    rememberFile(settings, MediaKind::Image, (trips / "b.jpg").string());
    rememberFile(settings, MediaKind::Image, (trips / "c.jpg").string());
    require(settings.folderMemory.size() == 3 && settings.folderMemory.front().file == (trips / "c.jpg").string(),
            "re-remembering a folder replaces and moves it to the front");
    require(recallFolder(settings, MediaKind::Video, trips.string())->position == 33.5 &&
                recallFolder(settings, MediaKind::Image, trips.string())->file == (trips / "c.jpg").string(),
            "memory is kept per media kind");
    require(tabFolder(settings, MediaKind::Image, 0) == pictures.string() &&
                tabFolder(settings, MediaKind::Image, 1) == defaultFolder(MediaKind::Image) &&
                tabFolder(settings, MediaKind::Image, 2) == defaultFolder(MediaKind::Image),
            "empty or missing tab folders fall back to the default folder");
    for (int i = 0; i < 250; ++i) rememberFile(settings, MediaKind::Image, (root / std::to_string(i) / "x.jpg").string());
    require(settings.folderMemory.size() == MaxFolderMemory && recallFolder(settings, MediaKind::Image, pictures.string()) &&
                !recallFolder(settings, MediaKind::Image, trips.string()),
            "memory is capped but keeps tab folders");
    store.save(settings);
    loaded = store.load();
    require(loaded.imageTabs == settings.imageTabs && loaded.imageTab == 2 && loaded.videoTab == 0 &&
                loaded.folderMemory.size() == MaxFolderMemory &&
                loaded.folderMemory.front().file == settings.folderMemory.front().file,
            "folder tabs and memory round trip");
    std::ofstream(store.path(), std::ios::trunc)
        << nlohmann::json({{"LastFolder", trips.string()}, {"LastFile", (trips / "b.jpg").string()}, {"Kind", 0}, {"Position", 0}}).dump();
    loaded = store.load();
    require(loaded.imageTabs[0] == trips.string() && loaded.imageTab == 0 &&
                recallFolder(loaded, MediaKind::Image, trips.string())->file == (trips / "b.jpg").string(),
            "settings from before folder tabs migrate the last folder and file");
    std::ofstream(store.path(), std::ios::trunc) << R"({"ImageTab": 3})";
    rejects([&] { store.load(); }, "Invalid viewer settings", "invalid tab index rejected");

    std::ofstream(store.path(), std::ios::trunc) << R"({"Volume": 500, "SidebarWidth": 20, "Position": -4})";
    loaded = store.load();
    require(loaded.volume == 125 && loaded.sidebarWidth == 170 && loaded.position == 0, "out-of-range values clamped");
    std::ofstream(store.path(), std::ios::trunc) << R"({"ActualSize": true})";
    require(store.load().sizing == ImageSizing::Actual, "an older ActualSize setting maps to 1:1");
    std::ofstream(store.path(), std::ios::trunc) << R"({"Mode": 9})";
    rejects([&] { store.load(); }, "Invalid viewer settings", "invalid enum rejected");
    std::ofstream(store.path(), std::ios::trunc) << "{broken";
    rejects([&] { store.load(); }, "Invalid viewer settings", "malformed JSON rejected");
}

// The MimeType line of a desktop file in data/.
std::string desktopMimeTypes(const std::string& identity)
{
    std::ifstream input(std::filesystem::path(XVISTA_SOURCE_DIR) / "data" / (identity + ".desktop"));
    std::string line;
    while (std::getline(input, line)) if (line.rfind("MimeType=", 0) == 0) return line.substr(9);
    throw std::runtime_error("No MimeType in " + identity + ".desktop");
}

void productTests()
{
    const auto& xvista = Product::forId(ProductId::XVista);
    const auto& xipv = Product::forId(ProductId::XIPV);
    const auto& xvmp = Product::forId(ProductId::XVMP);
    require(std::string(xvista.applicationId) == "org.tianwang.xvista" && std::string(xvista.settingsFolder) == "xvista",
            "XVista keeps its identity and settings");
    require(std::string(xipv.applicationId) == "org.tianwang.xipv" && std::string(xvmp.applicationId) == "org.tianwang.xvmp",
            "products have their own application IDs");
    require(xipv.settingsDirectory() != xvista.settingsDirectory() && xvmp.settingsDirectory() != xipv.settingsDirectory(),
            "products have their own settings directories");

    require(xvista.bothKinds() && !xipv.bothKinds() && !xvmp.bothKinds(), "only XVista shows both kinds");
    require(xipv.accept(MediaKind::Video) == MediaKind::Image && xvmp.accept(MediaKind::Image) == MediaKind::Video &&
            xvista.accept(MediaKind::Video) == MediaKind::Video, "accept forces the product's kind");

    require(xvista.refusal("/m/clip.mp4").empty() && xvista.refusal("/m/photo.jpg").empty(), "XVista opens both kinds");
    require(xipv.refusal("/m/clip.MP4") == "XIPV opens images only. Open videos with XVMP or XVista.", "XIPV refuses videos");
    require(xvmp.refusal("/m/photo.png") == "XVMP plays videos only. Open images with XIPV or XVista.", "XVMP refuses images");
    require(xipv.refusal("/m/photo.png").empty() && xvmp.refusal("/m/clip.mkv").empty(), "own kind accepted");
    require(xipv.refusal("/m/folder").empty() && xvmp.refusal("/m/notes.txt").empty(),
            "folders and unknown extensions are left to the normal checks");

    require(xipv.title(std::string("/m/x.png")) == "x.png - XIPV" && xvmp.title(std::nullopt) == "XVMP", "window titles");

    require(xipv.extensions() == ImageExtensions && xvmp.extensions() == VideoExtensions &&
            xvista.extensions().size() == ImageExtensions.size() + VideoExtensions.size(), "Open dialog extensions");
    for (const auto* product : {&xvista, &xipv, &xvmp}) {
        std::string expected;
        for (const auto& type : product->mimeTypes()) expected += type + ";";
        require(desktopMimeTypes(product->applicationId) == expected,
                std::string(product->name) + " desktop file lists the product's MIME types");
    }
    const auto startsWith = [](const std::vector<std::string>& types, const std::string& prefix) {
        return std::all_of(types.begin(), types.end(), [&](const std::string& type) { return type.rfind(prefix, 0) == 0; });
    };
    require(startsWith(xipv.mimeTypes(), "image/") && startsWith(xvmp.mimeTypes(), "video/"),
            "single-kind products list only their kind");

    ViewerSettings video;
    video.kind = MediaKind::Video;
    video.lastFile = "/m/clip.mp4";
    video.lastFolder = "/m";
    video.position = 12;
    auto settings = video;
    xipv.normalize(settings);
    require(settings.kind == MediaKind::Image && !settings.lastFile && !settings.lastFolder && settings.position == 0,
            "XIPV drops a remembered video");
    settings = video;
    xvmp.normalize(settings);
    xvista.normalize(settings);
    require(settings.kind == MediaKind::Video && settings.lastFile == video.lastFile &&
            settings.lastFolder == video.lastFolder && settings.position == 12, "XVMP and XVista keep a remembered video");
    settings = video;
    settings.lastFile = "/m/photo.jpg";
    xipv.normalize(settings);
    require(settings.kind == MediaKind::Image && settings.lastFile && settings.lastFolder, "XIPV keeps a remembered image");
}

std::string srgbProfile()
{
    cmsHPROFILE profile = cmsCreate_sRGBProfile();
    cmsUInt32Number size = 0;
    cmsSaveProfileToMem(profile, nullptr, &size);
    std::string data(size, '\0');
    cmsSaveProfileToMem(profile, data.data(), &size);
    cmsCloseProfile(profile);
    return data;
}

std::string srgbProfileBase64()
{
    const auto data = srgbProfile();
    gchar* encoded = g_base64_encode(reinterpret_cast<const guchar*>(data.data()), data.size());
    std::string result = encoded;
    g_free(encoded);
    return result;
}

// Inserts an iCCP chunk after IHDR. gdk-pixbuf before 2.42.11 (Ubuntu 24.04) cannot save PNG ICC profiles
// because it sets the profile before the RGB header, so libpng rejects it as an RGB profile on a grayscale PNG.
void addPngIcc(const std::filesystem::path& path, const std::string& profile)
{
    std::ifstream input(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(input)), {});
    input.close();
    // zlib stream with one stored (uncompressed) deflate block; sRGB profiles are far below 64 KiB.
    const auto length = static_cast<unsigned>(profile.size());
    std::string stream("\x78\x01\x01", 3);
    stream += {static_cast<char>(length & 255), static_cast<char>(length >> 8),
               static_cast<char>(~length & 255), static_cast<char>((~length >> 8) & 255)};
    stream += profile;
    unsigned a = 1, b = 0;
    for (unsigned char byte : profile) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    stream += be32((b << 16) | a);
    const std::string chunk = "iCCP" + std::string("ICC profile\0\0", 13) + stream;
    data.insert(33, be32(static_cast<unsigned>(chunk.size() - 4)) + chunk + be32(crc32(chunk)));
    std::ofstream(path, std::ios::binary | std::ios::trunc) << data;
}

void imageTests(const std::filesystem::path& root)
{
    const auto folder = root / "images";
    std::filesystem::create_directories(folder);
    const auto rotated = folder / "rotated.jpg";
    savePixbuf(rotated, 40, 20, "jpeg");
    addExifOrientation(rotated);
    ImageLoader loader;
    auto frame = loader.load(rotated, 1024, 1024, true);
    require(frame->format == "Jpeg" && frame->depth == 8, "JPEG format and depth");
    require(frame->width == 20 && frame->height == 40 && frame->pixelWidth == 20 && frame->pixelHeight == 40,
            "EXIF orientation 6 rotates the image");
    require(frame->colorDescription == "SDR -> sRGB" && frame->texture && frame->fileSize > 0, "untagged image is SDR sRGB");
    require(gdk_texture_get_width(frame->texture.get()) == 20, "texture uses the oriented size");

    const auto large = folder / "large.png";
    savePixbuf(large, 3000, 1500, "png");
    const int before = loader.decodeCount();
    frame = loader.load(large, 600, 600, false);
    require(frame->width == 3000 && frame->height == 1500, "fit keeps the original size in the info line");
    require(frame->pixelWidth <= 600 && frame->pixelHeight <= 600 && frame->pixelWidth >= 590, "fit decodes the preview box");
    require(frame->format == "Png", "PNG format name");
    loader.load(large, 600, 600, false);
    require(loader.decodeCount() == before + 1, "repeat load served from the cache");
    frame = loader.load(large, 600, 600, true);
    require(frame->pixelWidth == 3000, "1:1 decodes every pixel");

    // JPEG goes through libjpeg-turbo's DCT scaling, then exactly into the box, also when EXIF turns it.
    const auto largeJpeg = folder / "large.jpg";
    savePixbuf(largeJpeg, 3000, 1500, "jpeg");
    frame = loader.load(largeJpeg, 600, 600, false);
    require(frame->format == "Jpeg" && frame->width == 3000 && frame->pixelWidth == 600 && frame->pixelHeight == 300,
            "JPEG fit decodes to the preview box: " + std::to_string(frame->pixelWidth) + "x" + std::to_string(frame->pixelHeight));
    const auto turnedJpeg = folder / "turned.jpg";
    savePixbuf(turnedJpeg, 1600, 800, "jpeg");
    addExifOrientation(turnedJpeg);
    frame = loader.load(turnedJpeg, 400, 300, false);
    require(frame->width == 800 && frame->height == 1600 && frame->pixelWidth == 150 && frame->pixelHeight == 300,
            "rotated JPEG fit stays in the box: " + std::to_string(frame->pixelWidth) + "x" + std::to_string(frame->pixelHeight));
    frame = loader.load(turnedJpeg, 400, 300, true);
    require(frame->pixelWidth == 800 && frame->pixelHeight == 1600, "rotated JPEG at 1:1");
    const auto bmp = folder / "probe.bmp";
    savePixbuf(bmp, 37, 23, "bmp");
    const auto probed = probeImage(bmp);
    require(probed && probed->format == "Bmp" && probed->width == 37 && probed->height == 23, "BMP size read from its header");
    const auto probedJpeg = probeImage(turnedJpeg);
    require(probedJpeg && probedJpeg->format == "Jpeg" && probedJpeg->width == 1600 && probedJpeg->height == 800,
            "JPEG size read from its frame header");
    const auto svg = folder / "probe.svg";
    std::ofstream(svg) << "<?xml version=\"1.0\"?>\n<!-- <svgish> -->\n<svg xmlns=\"http://www.w3.org/2000/svg\" stroke-width=\"9\"\n"
                          "  width=\"2in\" viewBox=\"0 0 400,100\"><rect width=\"5\" height=\"5\"/></svg>\n";
    const auto probedSvg = probeImage(svg);
    require(probedSvg && probedSvg->format == "Svg" && probedSvg->width == 180 && probedSvg->height == 45,
            "SVG size read from its root element");

    const auto tagged = folder / "tagged.png";
    const auto icc = srgbProfileBase64();
    savePixbuf(tagged, 16, 16, "png");
    addPngIcc(tagged, srgbProfile());
    frame = loader.load(tagged, 512, 512, false);
    require(frame->colorDescription.find("-> sRGB (ICC)") != std::string::npos, "embedded ICC profile converted: " + frame->colorDescription);
    const auto taggedJpeg = folder / "tagged.jpg";
    savePixbuf(taggedJpeg, 16, 16, "jpeg", "icc-profile", icc.c_str());
    frame = loader.load(taggedJpeg, 512, 512, false);
    require(frame->colorDescription.find("sRGB") == 0 && frame->colorDescription.find("(ICC)") != std::string::npos,
            "JPEG ICC profile described: " + frame->colorDescription);

    const auto huge = folder / "huge.png";
    hugePngHeader(huge, 6000, 5000);
    rejects([&] { loader.load(huge, 512, 512, true); }, "1:1 display is limited to 24 megapixels", "1:1 megapixel limit");
    hugePngHeader(huge, 12000, 10000);
    rejects([&] { loader.load(huge, 512, 512, false); }, "above 100 megapixels", "100 megapixel limit");
    const auto fake = folder / "fake.jpg";
    std::ofstream(fake) << "not an image";
    rejects([&] { loader.load(fake, 512, 512, false); }, "No installed image decoder", "unknown data rejected");
    rejects([&] { loader.load(folder / "gone.jpg", 512, 512, false); }, "no longer exists", "missing file rejected");
    CancelToken cancel;
    cancel.cancel();
    rejects([&] { loader.load(tagged, 300, 300, false, &cancel); }, "cancel", "cancelled decode");

    auto rows = readImageMetadata(rotated);
    const auto has = [&](const std::string& name, const std::string& value) {
        return std::any_of(rows.begin(), rows.end(), [&](const MediaDetail& row) {
            return row.name == name && (value.empty() || row.value.find(value) != std::string::npos);
        });
    };
    require(has("Image / Format", "Jpeg") && has("Image / Size", "40 x 20"), "basic image metadata");
    require(has("EXIF / Exif.Image.Orientation", "") || has("Metadata", "libgexiv2"), "EXIF orientation field listed");
    auto file = fileDetails(rotated);
    require(file.size() == 3 && file[0].name == "File / Path" && file[1].value.find(" bytes") != std::string::npos &&
                file[2].value.size() == 19,
            "file detail rows");
}

void runPipeline(const std::string& description)
{
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(description.c_str(), &error);
    if (!pipeline) throw std::runtime_error(error ? error->message : "pipeline");
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GstBus* bus = gst_element_get_bus(pipeline);
    GstMessage* message = gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    const bool ok = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    if (message) gst_message_unref(message);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    if (!ok) throw std::runtime_error("fixture pipeline failed: " + description);
}

void videoTests(const std::filesystem::path& root)
{
    const auto folder = root / "videos";
    std::filesystem::create_directories(folder);
    const auto clip = folder / "clip.mkv";
    runPipeline("videotestsrc num-buffers=90 ! video/x-raw,width=320,height=240,framerate=30/1 ! x264enc key-int-max=15 ! "
                "matroskamux name=mux ! filesink location=\"" + clip.string() + "\" "
                "audiotestsrc num-buffers=130 ! audio/x-raw,rate=48000,channels=2 ! audioconvert ! vorbisenc ! mux.");
    // Two cues: GStreamer 1.24 (Ubuntu 24.04) only typefinds subtitle files of at least 129 bytes.
    std::ofstream(folder / "clip.srt") << "1\n00:00:00,000 --> 00:00:02,500\nHello XVista\n\n"
                                          "2\n00:00:02,500 --> 00:00:03,000\nSecond cue, long enough for GStreamer to detect the sidecar subtitle file\n";
    require(sidecarSubtitle(clip) == (folder / "clip.srt").string(), "sidecar subtitle found");

    VideoPlayer player(false, true);
    int frames = 0, width = 0;
    std::string error;
    player.onFrame = [&](GdkTexture* texture) {
        if (!texture) return;
        ++frames;
        width = gdk_texture_get_width(texture);
    };
    player.onError = [&](const std::string& message) { error = message; };
    // Above 100% is a digital boost; the limit still holds.
    player.setVolume(125);
    require(std::abs(player.volume() - 125) < 0.5, "volume boost reaches playbin: " + std::to_string(player.volume()));
    player.setVolume(400);
    require(std::abs(player.volume() - MaxVolume) < 0.5, "volume boost is clamped: " + std::to_string(player.volume()));
    player.setVolume(20);
    player.open(clip, true);
    waitFor([&] { return player.state().loaded || !error.empty(); }, "video loads");
    require(error.empty(), "video error: " + error);
    waitFor([&] { return frames > 0; }, "first frame shown while paused");
    auto state = player.state();
    require(state.paused && !state.ended && width == 320, "paused open shows the first frame");
    require(std::abs(state.duration - 3.0) < 0.2, "duration read: " + std::to_string(state.duration));
    require(state.description.find("320 x 240 | 30 fps") != std::string::npos, "video description: " + state.description);
    require(state.audio.find("48000 Hz | 2 channels") != std::string::npos, "audio description: " + state.audio);
    require(state.color.find(" / i420") != std::string::npos || !state.color.empty(), "color line: " + state.color);
    require(!state.decoder.empty() && !state.hardware, "software decoder named: " + state.decoder);

    waitFor([&] { return player.subtitleCount() > 0; }, "sidecar subtitle track");
    auto tracks = player.subtitleTracks();
    require(tracks.size() == 1 && tracks[0].external && tracks[0].title == "clip.srt", "external subtitle track listed");
    require(player.subtitlesVisible(), "subtitles visible by default");
    player.setSubtitlesVisible(false);
    require(!player.subtitlesVisible(), "subtitles hidden");
    player.selectSubtitle(0);
    require(player.subtitlesVisible(), "selecting a track shows subtitles");

    player.frameStep();
    waitFor([&] { return player.state().position > 0.02; }, "frame step advances one frame");
    require(std::abs(player.state().position - 1.0 / 30) < 0.01, "stepped exactly one frame");
    player.seek(1.5, true);
    waitFor([&] { return std::abs(player.state().position - 1.5) < 0.04; }, "accurate seek while paused");
    player.frameStep(true);
    for (int step = 1; step <= 2; ++step) {
        if (step > 1) player.frameStep(true);
        const double expected = 1.5 - step / 30.0;
        try {
            waitFor([&] { return std::abs(player.state().position - expected) < 0.01; }, "previous frame", 3000);
        } catch (const std::exception&) {
            throw std::runtime_error("previous frame " + std::to_string(step) + ": " + std::to_string(player.state().position));
        }
    }

    auto rows = player.readMetadata();
    const auto has = [&](const std::string& part) {
        return std::any_of(rows.begin(), rows.end(), [&](const MediaDetail& row) { return row.name.find(part) != std::string::npos; });
    };
    require(has("track-list / video 0 / params / width") && has("track-list / audio 0 /") && has("duration"),
            "video metadata rows");

    player.pause();
    require(!player.state().paused, "pause toggles to playing");
    waitFor([&] { return player.state().ended; }, "playback reaches the end", 10000);
    player.seek(0, true);
    player.play();
    waitFor([&] { return !player.state().ended && player.state().position < 1; }, "replay after the end");

    player.open(clip, true, 2.0);
    waitFor([&] { return player.state().loaded; }, "reopen at saved position");
    waitFor([&] { return std::abs(player.state().position - 2.0) < 0.05; }, "start position restored");
    player.stop();
    require(!player.state().loaded && player.state().path.empty(), "stop clears the state");

    const auto broken = folder / "broken.mp4";
    std::ofstream(broken) << "not a video";
    error.clear();
    player.open(broken);
    waitFor([&] { return !error.empty(); }, "broken video reports an error");
    require(error.find("Cannot play") == 0, "error text: " + error);
}

std::string joinedList(const std::vector<std::string>& list)
{
    std::string text;
    for (const auto& item : list) text += (text.empty() ? "" : " ") + item;
    return text;
}

void formatTests(const std::filesystem::path& root)
{
    require(normalizeExtensions({"JPG", ".png", "jpg", " .Tif ", "", "."}) == std::vector<std::string>{".jpg", ".png", ".tif"},
            "extensions are lowercased, dotted, deduplicated and sorted");
    require(selectExtensions({".png", ".jpg", ".svg"}, {"SVG", "png", "xbm"}, {".jpg"}) == std::vector<std::string>{".png", ".svg"},
            "only reported candidates are selected");
    require(selectExtensions({".png", ".jpg"}, {"xbm"}, {".JPG", "png"}) == std::vector<std::string>{".jpg", ".png"},
            "nothing reported falls back to the static list");

    FormatCapabilities valid{FormatProbeVersion, "1.2.3", std::vector<std::string>{".png"}, std::vector<std::string>{".mp4"}};
    require(needsFormatProbe(std::nullopt, "1.2.3", true, true), "missing capabilities are probed");
    require(!needsFormatProbe(valid, "1.2.3", true, true), "valid capabilities are reused");
    auto changed = valid;
    changed.probeVersion = FormatProbeVersion + 1;
    require(needsFormatProbe(changed, "1.2.3", true, true), "another probe version is probed");
    require(needsFormatProbe(valid, "1.2.4", true, true), "an upgrade is probed");
    changed = valid;
    changed.videoExtensions.reset();
    require(needsFormatProbe(changed, "1.2.3", true, true) && !needsFormatProbe(changed, "1.2.3", true, false),
            "a list is only required for a kind the product shows");

    const auto folder = root / "formats";
    std::filesystem::create_directories(folder);
    SettingsStore store(folder);
    ViewerSettings settings;
    settings.formatCapabilities = valid;
    store.save(settings);
    require(store.load().formatCapabilities == valid, "capabilities round-trip through settings.json");
    changed = valid;
    changed.imageExtensions.reset();
    settings.formatCapabilities = changed;
    store.save(settings);
    require(store.load().formatCapabilities == changed, "an absent list stays absent");
    const auto loadText = [&](const std::string& capabilities) {
        std::ofstream(folder / "settings.json", std::ios::trunc)
            << "{\"Volume\": 40" << (capabilities.empty() ? "" : ", \"FormatCapabilities\": " + capabilities) << "}";
        return store.load();
    };
    auto old = loadText("");
    require(!old.formatCapabilities && old.volume == 40, "settings without capabilities still load");
    for (const auto* damaged : {"\"x\"", "{\"ProbeVersion\": 1}", "{\"ProbeVersion\": 1, \"AppVersion\": \"1\", \"ImageExtensions\": [3]}",
                                "{\"ProbeVersion\": 1, \"AppVersion\": \"1\", \"VideoExtensions\": []}",
                                "{\"ProbeVersion\": 1, \"AppVersion\": \"1\", \"ImageExtensions\": [\".png\", \".exe\"]}"}) {
        const auto loaded = loadText(damaged);
        require(!loaded.formatCapabilities && loaded.volume == 40, std::string("damaged capabilities are ignored: ") + damaged);
    }
    require(loadText("{\"ProbeVersion\": 1, \"AppVersion\": \"1\", \"ImageExtensions\": [\"PNG\", \".png\", \"jpg\"]}")
                    .formatCapabilities->imageExtensions == std::vector<std::string>{".jpg", ".png"},
            "saved lists are normalized");

    // The detected list is the gate for folders and the Open dialog; open files keep their kind.
    applyFormatCapabilities({FormatProbeVersion, "1", std::vector<std::string>{".png"}, std::nullopt});
    touch(folder / "a.png");
    touch(folder / "b.jpg");
    const bool gated = !mediaKind("b.jpg") && mediaKind("a.PNG") == MediaKind::Image && knownMediaKind("b.jpg") == MediaKind::Image &&
                       readFolder(folder, MediaKind::Image).files == std::vector<std::string>{(folder / "a.png").string()} &&
                       Product::forId(ProductId::XIPV).extensions() == std::vector<std::string>{".png"} &&
                       supportedExtensions(MediaKind::Video) == VideoExtensions;
    applyFormatCapabilities({});
    require(gated, "the detected lists gate folders and the Open dialog");
    require(mediaKind("b.jpg") == MediaKind::Image, "without detected lists the static lists gate");

    const auto started = std::chrono::steady_clock::now();
    const auto probed = probeFormats("test", true, true);
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const auto within = [](const std::vector<std::string>& list, const std::vector<std::string>& candidates) {
        return !list.empty() && std::all_of(list.begin(), list.end(), [&](const std::string& extension) {
            return std::find(candidates.begin(), candidates.end(), extension) != candidates.end();
        });
    };
    require(probed.imageExtensions && within(*probed.imageExtensions, ImageCandidates) && probed.videoExtensions &&
                within(*probed.videoExtensions, VideoCandidates), "the real probe returns candidates only");
    // gdk-pixbuf always has PNG and JPEG, which the image tests above decoded.
    const auto& images = *probed.imageExtensions;
    require(std::find(images.begin(), images.end(), ".png") != images.end() &&
                std::find(images.begin(), images.end(), ".jpg") != images.end(), "PNG and JPEG are detected");
    require(probed.imageExtensions == normalizeExtensions(*probed.imageExtensions) &&
                probed.videoExtensions == normalizeExtensions(*probed.videoExtensions), "probed lists are normalized");
    require(!probeFormats("test", true, false).videoExtensions, "an image-only product probes images only");
    std::cout << "Detected images (" << images.size() << "): " << joinedList(images) << '\n'
              << "Detected videos (" << probed.videoExtensions->size() << "): " << joinedList(*probed.videoExtensions) << '\n'
              << "Probe time: " << elapsed << " s\n";
}
} // namespace

int main()
{
    gst_init(nullptr, nullptr);
    GError* error = nullptr;
    char* temporary = g_dir_make_tmp("xvista-tests-XXXXXX", &error);
    if (!temporary) {
        std::cerr << error->message << '\n';
        g_error_free(error);
        return 1;
    }
    const std::filesystem::path root(temporary);
    g_free(temporary);
    try {
        mediaTests(root);
        std::cout << "PASS: media kinds, natural order and folder reading\n";
        navigationTests();
        std::cout << "PASS: six playback modes and navigation history\n";
        settingsTests(root);
        std::cout << "PASS: WVista-compatible settings, validation and placement merge\n";
        productTests();
        std::cout << "PASS: XVista, XIPV and XVMP product rules\n";
        imageTests(root);
        std::cout << "PASS: image decode, EXIF orientation, ICC, preview cache, limits and metadata\n";
        videoTests(root);
        std::cout << "PASS: video load, frames, subtitles, frame step, seek, EOS and errors\n";
        formatTests(root);
        std::cout << "PASS: format detection, re-probe rules, settings and the runtime gate\n";
        std::cout << assertions << " assertions passed\n";
        std::filesystem::remove_all(root);
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << "FAIL: " << failure.what() << "\nArtifacts: " << root << '\n';
        return 1;
    }
}
