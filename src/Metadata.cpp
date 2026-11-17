#include "Metadata.h"
#include "ImageLoader.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <ctime>
#include <mutex>

namespace xvista {
namespace {
// libgexiv2 ships without headers on this platform; bind the few calls the viewer needs at run time.
struct Gexiv2 {
    using New = void* (*)();
    using OpenPath = gboolean (*)(void*, const gchar*, GError**);
    using Tags = gchar** (*)(void*);
    using Interpreted = gchar* (*)(void*, const gchar*, GError**);
    using Initialize = gboolean (*)();
    New create = nullptr;
    OpenPath openPath = nullptr;
    Tags exif = nullptr, iptc = nullptr, xmp = nullptr;
    Interpreted interpreted = nullptr;
    bool ready = false;
};

const Gexiv2& gexiv2()
{
    static Gexiv2 api;
    static std::once_flag once;
    std::call_once(once, [] {
        void* library = dlopen("libgexiv2.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!library) return;
        auto initialize = reinterpret_cast<Gexiv2::Initialize>(dlsym(library, "gexiv2_initialize"));
        api.create = reinterpret_cast<Gexiv2::New>(dlsym(library, "gexiv2_metadata_new"));
        api.openPath = reinterpret_cast<Gexiv2::OpenPath>(dlsym(library, "gexiv2_metadata_open_path"));
        api.exif = reinterpret_cast<Gexiv2::Tags>(dlsym(library, "gexiv2_metadata_get_exif_tags"));
        api.iptc = reinterpret_cast<Gexiv2::Tags>(dlsym(library, "gexiv2_metadata_get_iptc_tags"));
        api.xmp = reinterpret_cast<Gexiv2::Tags>(dlsym(library, "gexiv2_metadata_get_xmp_tags"));
        api.interpreted = reinterpret_cast<Gexiv2::Interpreted>(dlsym(library, "gexiv2_metadata_try_get_tag_interpreted_string"));
        api.ready = initialize && api.create && api.openPath && api.exif && api.iptc && api.xmp && api.interpreted && initialize();
    });
    return api;
}

std::string clean(std::string value)
{
    for (auto& c : value)
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    while (!value.empty() && (value.back() == ' ' || value.back() == '\0')) value.pop_back();
    if (!g_utf8_validate(value.c_str(), static_cast<gssize>(value.size()), nullptr)) {
        gchar* fixed = g_utf8_make_valid(value.c_str(), static_cast<gssize>(value.size()));
        value = fixed;
        g_free(fixed);
    }
    if (value.size() > 2000) value = value.substr(0, 2000) + "...";
    return value;
}

void addTags(std::vector<MediaDetail>& rows, const Gexiv2& api, void* metadata, Gexiv2::Tags list, const char* prefix,
             const CancelToken* cancel)
{
    gchar** tags = list(metadata);
    if (!tags) return;
    for (gchar** tag = tags; *tag; ++tag) {
        if (cancel && cancel->cancelled()) break;
        GError* error = nullptr;
        gchar* value = api.interpreted(metadata, *tag, &error);
        if (error) g_error_free(error);
        if (!value) continue;
        auto text = clean(value);
        g_free(value);
        if (!text.empty()) rows.push_back({std::string(prefix) + *tag, text});
    }
    g_strfreev(tags);
}
} // namespace

std::vector<MediaDetail> fileDetails(const std::string& path)
{
    std::vector<MediaDetail> rows{{"File / Path", path}};
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) return rows;
    // N0 formatting, as WVista shows the byte count.
    auto bytes = std::to_string(info.st_size);
    for (auto i = static_cast<int>(bytes.size()) - 3; i > 0; i -= 3) bytes.insert(static_cast<std::size_t>(i), ",");
    rows.push_back({"File / Size", bytes + " bytes"});
    std::tm local {};
    localtime_r(&info.st_mtime, &local);
    char text[32] = {};
    std::strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &local);
    rows.push_back({"File / Modified", text});
    return rows;
}

std::vector<MediaDetail> readImageMetadata(const std::string& path, const CancelToken* cancel)
{
    std::vector<MediaDetail> rows;
    if (auto info = probeImage(path)) {
        rows.push_back({"Image / Format", info->format});
        rows.push_back({"Image / Size", std::to_string(info->width) + " x " + std::to_string(info->height)});
        rows.push_back({"Image / Depth", std::to_string(info->depth) + "-bit"});
    }
    if (cancel) cancel->check();
    const auto& api = gexiv2();
    if (!api.ready) {
        rows.push_back({"Metadata", "EXIF, IPTC and XMP need libgexiv2, which is not installed."});
        return rows;
    }
    void* metadata = api.create();
    if (!metadata) return rows;
    GError* error = nullptr;
    if (api.openPath(metadata, path.c_str(), &error)) {
        addTags(rows, api, metadata, api.exif, "EXIF / ", cancel);
        addTags(rows, api, metadata, api.iptc, "IPTC / ", cancel);
        addTags(rows, api, metadata, api.xmp, "XMP / ", cancel);
    }
    if (error) g_error_free(error);
    g_object_unref(metadata);
    if (cancel) cancel->check();
    return rows;
}
} // namespace xvista
