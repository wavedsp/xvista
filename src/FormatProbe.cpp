/************************************************************************
 *
 *  XVista - Format Capability Detection
 *
 *  FILE:      FormatProbe.cpp
 *
 *  PURPOSE:   Images: the extensions of the enabled gdk-pixbuf loaders,
 *             which ImageLoader and the metadata reader both go through.
 *             Videos: a candidate is supported when the GStreamer registry
 *             has a demuxer for its container and a decoder for the video
 *             codec that container usually carries, the elements playbin
 *             would pick. No pipeline is built, so detection is quick.
 *
 *  Update:    2026.11 First-run format detection
 *
 ************************************************************************/

#include "FormatProbe.h"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gst/gst.h>
#include <algorithm>
#include <iostream>
#include <iterator>

namespace xvista {
const std::vector<std::string> ImageCandidates = {".jpg", ".jpeg", ".jpe", ".heic", ".heif", ".png", ".bmp", ".webp",
    ".avif", ".gif", ".tif", ".tiff", ".jxl", ".hdr", ".exr", ".jfif", ".ico", ".svg", ".tga", ".psd", ".dng", ".cr2",
    ".nef", ".arw", ".xpm", ".qoi"};
const std::vector<std::string> VideoCandidates = {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".mkv", ".webm", ".mpg",
    ".mpeg", ".ts", ".m2ts", ".mts", ".flv", ".f4v", ".ogv", ".3gp", ".3g2", ".asf", ".vob", ".mxf"};

namespace {
struct Container {
    std::vector<const char*> extensions;
    std::vector<const char*> demuxerCaps; // any one
    std::vector<const char*> decoderCaps; // any one
};

const char* const H264 = "video/x-h264";
const char* const Mpeg2 = "video/mpeg, mpegversion=(int)2, systemstream=(boolean)false";

const std::vector<Container> Containers = {
    {{".mp4", ".m4v", ".mov", ".3gp", ".3g2", ".f4v"}, {"video/quicktime"}, {H264}},
    {{".mkv"}, {"video/x-matroska"}, {H264}},
    {{".webm"}, {"video/webm", "video/x-matroska"}, {"video/x-vp8", "video/x-vp9"}},
    {{".avi"}, {"video/x-msvideo"},
     {H264, "video/mpeg, mpegversion=(int)4, systemstream=(boolean)false", "video/x-divx", "video/x-xvid"}},
    {{".wmv", ".asf"}, {"video/x-ms-asf"}, {"video/x-wmv"}},
    {{".mpg", ".mpeg", ".vob"}, {"video/mpeg, systemstream=(boolean)true"}, {Mpeg2}},
    {{".ts", ".m2ts", ".mts"}, {"video/mpegts, systemstream=(boolean)true"}, {H264}},
    {{".flv"}, {"video/x-flv"}, {H264, "video/x-flash-video"}},
    {{".ogv"}, {"application/ogg"}, {"video/x-theora"}},
    {{".mxf"}, {"application/mxf"}, {Mpeg2, H264}},
};

// True when a factory in list (playbin's minimum rank) accepts one of the caps on its sink pad.
bool accepts(GList* factories, const std::vector<const char*>& caps)
{
    for (const auto* text : caps) {
        GstCaps* parsed = gst_caps_from_string(text);
        if (!parsed) continue;
        GList* matches = gst_element_factory_list_filter(factories, parsed, GST_PAD_SINK, FALSE);
        gst_caps_unref(parsed);
        const bool found = matches != nullptr;
        gst_plugin_feature_list_free(matches);
        if (found) return true;
    }
    return false;
}

std::vector<std::string> safely(std::vector<std::string> (*detect)(), const std::vector<std::string>& candidates,
                                const std::vector<std::string>& fallback, const char* kind)
{
    try {
        return selectExtensions(candidates, detect(), fallback);
    } catch (const std::exception& error) {
        std::cerr << "xvista: " << kind << " format detection failed: " << error.what() << '\n';
    } catch (...) {
        std::cerr << "xvista: " << kind << " format detection failed.\n";
    }
    return normalizeExtensions(fallback);
}

bool validList(const std::optional<std::vector<std::string>>& list)
{
    return list && !list->empty();
}
} // namespace

std::vector<std::string> normalizeExtensions(const std::vector<std::string>& extensions)
{
    std::vector<std::string> result;
    for (auto extension : extensions) {
        extension.erase(0, extension.find_first_not_of(" \t"));
        extension.erase(extension.find_last_not_of(" \t") + 1);
        for (auto& c : extension) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (extension.empty() || extension == ".") continue;
        if (extension[0] != '.') extension.insert(extension.begin(), '.');
        result.push_back(extension);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::vector<std::string> selectExtensions(const std::vector<std::string>& candidates, const std::vector<std::string>& reported,
                                          const std::vector<std::string>& fallback)
{
    const auto allowed = normalizeExtensions(candidates), found = normalizeExtensions(reported);
    std::vector<std::string> result;
    std::set_intersection(allowed.begin(), allowed.end(), found.begin(), found.end(), std::back_inserter(result));
    return result.empty() ? normalizeExtensions(fallback) : result;
}

std::vector<std::string> pixbufExtensions()
{
    std::vector<std::string> result;
    GSList* formats = gdk_pixbuf_get_formats();
    for (GSList* item = formats; item; item = item->next) {
        auto* format = static_cast<GdkPixbufFormat*>(item->data);
        if (gdk_pixbuf_format_is_disabled(format)) continue;
        gchar** extensions = gdk_pixbuf_format_get_extensions(format);
        for (gchar** extension = extensions; extension && *extension; ++extension) {
            result.emplace_back(*extension);
            // JFIF is the usual JPEG file format; the JPEG loader recognises it by content.
            if (result.back() == "jpg") result.emplace_back("jfif");
        }
        g_strfreev(extensions);
    }
    g_slist_free(formats);
    return normalizeExtensions(result);
}

std::vector<std::string> gstreamerExtensions()
{
    GError* error = nullptr;
    if (!gst_is_initialized() && !gst_init_check(nullptr, nullptr, &error)) {
        std::string message = error && error->message ? error->message : "GStreamer could not be initialized.";
        if (error) g_error_free(error);
        throw std::runtime_error(message);
    }
    GList* demuxers = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DEMUXER, GST_RANK_MARGINAL);
    GList* decoders = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO,
                                                            GST_RANK_MARGINAL);
    std::vector<std::string> result;
    for (const auto& container : Containers)
        if (accepts(demuxers, container.demuxerCaps) && accepts(decoders, container.decoderCaps))
            result.insert(result.end(), container.extensions.begin(), container.extensions.end());
    gst_plugin_feature_list_free(demuxers);
    gst_plugin_feature_list_free(decoders);
    return normalizeExtensions(result);
}

bool needsFormatProbe(const std::optional<FormatCapabilities>& saved, const std::string& appVersion, bool images, bool videos)
{
    return !saved || saved->probeVersion != FormatProbeVersion || saved->appVersion != appVersion ||
           (images && !validList(saved->imageExtensions)) || (videos && !validList(saved->videoExtensions));
}

FormatCapabilities probeFormats(const std::string& appVersion, bool images, bool videos)
{
    FormatCapabilities result;
    result.probeVersion = FormatProbeVersion;
    result.appVersion = appVersion;
    if (images) result.imageExtensions = safely(pixbufExtensions, ImageCandidates, ImageExtensions, "image");
    if (videos) result.videoExtensions = safely(gstreamerExtensions, VideoCandidates, VideoExtensions, "video");
    return result;
}

void applyFormatCapabilities(const FormatCapabilities& capabilities)
{
    setSupportedExtensions(MediaKind::Image, validList(capabilities.imageExtensions) ? *capabilities.imageExtensions
                                                                                    : ImageExtensions);
    setSupportedExtensions(MediaKind::Video, validList(capabilities.videoExtensions) ? *capabilities.videoExtensions
                                                                                    : VideoExtensions);
}

bool prepareFormatCapabilities(std::optional<FormatCapabilities>& saved, const std::string& appVersion, bool images,
                               bool videos)
{
    const bool probe = needsFormatProbe(saved, appVersion, images, videos);
    if (probe) saved = probeFormats(appVersion, images, videos);
    applyFormatCapabilities(*saved);
    return probe;
}
} // namespace xvista
