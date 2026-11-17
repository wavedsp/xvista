/************************************************************************
 *
 *  XVista - Product Descriptors
 *
 *  FILE:      Product.cpp
 *
 *  PURPOSE:   The three descriptors and the rules derived from them. The
 *             executable-specific choice is in CurrentProduct.cpp so this
 *             file, and everything else, is compiled once.
 *
 *  Update:    2026.11 XIPV and XVMP products
 *
 ************************************************************************/

#include "Product.h"
#include <filesystem>

namespace xvista {
namespace {
const std::vector<std::string> ImageMimeTypes = {"image/jpeg", "image/png", "image/bmp", "image/webp", "image/avif",
    "image/heic", "image/heif", "image/gif", "image/tiff", "image/jxl", "image/vnd.radiance", "image/x-exr"};
const std::vector<std::string> VideoMimeTypes = {"video/mp4", "video/x-m4v", "video/quicktime", "video/x-ms-wmv",
    "video/x-msvideo", "video/x-matroska", "video/webm", "video/mpeg", "video/mp2t"};

// Indexed by ProductId. XVista keeps the identity 1.0 used: org.tianwang.xvista and ~/.local/share/xvista.
const Product Products[] = {
    {ProductId::XVista, "XVista", "Folder-focused image viewer and video player", "Image and Video Viewer", "xvista",
     "org.tianwang.xvista", "xvista", "Graphics;Viewer;AudioVideo;Video;Player;", "",
     true, true},
    {ProductId::XIPV, "XIPV", "Image and Photo Viewer for Linux", "Image Viewer", "xipv", "org.tianwang.xipv", "xipv",
     "Graphics;Viewer;Photography;", "XIPV opens images only. Open videos with XVMP or XVista.",
     true, false},
    {ProductId::XVMP, "XVMP", "Movie and Video Player for Linux", "Video Player", "xvmp", "org.tianwang.xvmp", "xvmp",
     "AudioVideo;Video;Player;", "XVMP plays videos only. Open images with XIPV or XVista.",
     false, true},
};
} // namespace

const Product& Product::forId(ProductId id)
{
    return Products[static_cast<int>(id)];
}

bool Product::supports(MediaKind kind) const
{
    return kind == MediaKind::Image ? images : videos;
}

MediaKind Product::accept(MediaKind kind) const
{
    return supports(kind) ? kind : defaultKind();
}

std::vector<std::string> Product::extensions() const
{
    std::vector<std::string> result;
    if (images) result = supportedExtensions(MediaKind::Image);
    if (videos) {
        const auto list = supportedExtensions(MediaKind::Video);
        result.insert(result.end(), list.begin(), list.end());
    }
    return result;
}

std::vector<std::string> Product::mimeTypes() const
{
    std::vector<std::string> result;
    if (images) result = ImageMimeTypes;
    if (videos) result.insert(result.end(), VideoMimeTypes.begin(), VideoMimeTypes.end());
    return result;
}

std::filesystem::path Product::settingsDirectory() const
{
    return SettingsStore::defaultDirectory(settingsFolder);
}

std::string Product::title(const std::optional<std::string>& file) const
{
    return file ? std::filesystem::path(*file).filename().string() + " - " + name : std::string(name);
}

std::string Product::refusal(const std::string& path) const
{
    const auto kind = knownMediaKind(path);
    const bool refused = kind && !supports(*kind);
    return refused ? otherKindMessage : "";
}

void Product::normalize(ViewerSettings& settings) const
{
    settings.kind = accept(settings.kind);
    const bool otherKind = settings.lastFile && !refusal(*settings.lastFile).empty();
    if (otherKind) {
        settings.lastFile.reset();
        settings.lastFolder.reset();
        settings.position = 0;
    }
}
} // namespace xvista
