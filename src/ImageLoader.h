#pragma once
#include "Media.h"
#include <gdk/gdk.h>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace xvista {
struct ImageFrame {
    std::shared_ptr<GdkTexture> texture;
    int width = 0, height = 0;           // Original image size after EXIF orientation.
    int pixelWidth = 0, pixelHeight = 0; // Decoded preview size.
    int depth = 8;
    std::string format;
    std::string colorDescription;
    bool toneMapped = false;
    std::uintmax_t fileSize = 0;
};

struct ImageInfo {
    std::string format; // WVista spelling: Jpeg, Png, Heic, WebP...
    int width = 0, height = 0; // Stored size, before EXIF orientation.
    int depth = 8;
};
// Reads only the header; std::nullopt when the file is no JPEG, PNG, GIF, BMP or WebP and no installed gdk-pixbuf
// loader handles it.
std::optional<ImageInfo> probeImage(const std::string& path);

// Decodes images off the UI thread (JPEG with libjpeg-turbo, the rest through gdk-pixbuf) and keeps the three most
// recent previews (64 MiB at most).
// Fit decodes at most the preview box (128..4096 pixels); 1:1 decodes full size, limited to 24 megapixels.
class ImageLoader {
public:
    std::shared_ptr<const ImageFrame> load(const std::string& path, int width, int height, bool actualSize,
                                           const CancelToken* cancel = nullptr);
    void clear();
    int decodeCount() const;

private:
    struct Cached {
        std::string key;
        std::shared_ptr<const ImageFrame> frame;
        std::size_t bytes;
    };
    std::shared_ptr<const ImageFrame> find(const std::string& key);
    std::shared_ptr<const ImageFrame> decode(const std::string& path, int width, int height, bool actualSize,
                                             const CancelToken* cancel);
    std::mutex gate_;
    mutable std::mutex cacheLock_;
    std::list<Cached> cache_;
    std::size_t cachedBytes_ = 0;
    int decodeCount_ = 0;
};
} // namespace xvista
