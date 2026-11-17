/************************************************************************
 *
 *  XVista - Format Capability Detection
 *
 *  FILE:      FormatProbe.h
 *
 *  PURPOSE:   On first run (and after an upgrade or a probe change) ask
 *             gdk-pixbuf and the GStreamer registry which of a curated
 *             list of extensions this system can open. The result is
 *             saved in settings.json ("FormatCapabilities") and becomes
 *             the gate for folders, the Open dialog, drop and the command
 *             line (see supportedExtensions in Media.h). The static lists
 *             in Media.cpp stay the fallback and the Open With baseline.
 *
 *  Update:    2026.11 First-run format detection
 *
 ************************************************************************/

#pragma once
#include "Media.h"
#include <optional>
#include <string>
#include <vector>

namespace xvista {
// Bump when the candidates or the detection rules change, so saved results are probed again.
constexpr int FormatProbeVersion = 1;

// The only extensions detection may enable.
extern const std::vector<std::string> ImageCandidates;
extern const std::vector<std::string> VideoCandidates;

struct FormatCapabilities {
    int probeVersion = 0;
    std::string appVersion;
    // Absent for the kind a product does not show.
    std::optional<std::vector<std::string>> imageExtensions;
    std::optional<std::vector<std::string>> videoExtensions;
    bool operator==(const FormatCapabilities& other) const
    {
        return probeVersion == other.probeVersion && appVersion == other.appVersion &&
               imageExtensions == other.imageExtensions && videoExtensions == other.videoExtensions;
    }
};

// Lowercase, leading dot, without empty entries and duplicates, sorted.
std::vector<std::string> normalizeExtensions(const std::vector<std::string>& extensions);
// The candidates the decoders report, or the fallback when none is reported; normalized.
std::vector<std::string> selectExtensions(const std::vector<std::string>& candidates, const std::vector<std::string>& reported,
                                          const std::vector<std::string>& fallback);
// Extensions of the enabled gdk-pixbuf loaders, normalized (any extension, not only candidates).
std::vector<std::string> pixbufExtensions();
// The video candidates whose container has a GStreamer demuxer and a decoder for its usual video codec.
std::vector<std::string> gstreamerExtensions();
// True when saved is missing, from another probe version or app version, or lacks a list the product needs.
bool needsFormatProbe(const std::optional<FormatCapabilities>& saved, const std::string& appVersion, bool images, bool videos);
// Detects the lists the product needs. Never throws and never returns an empty list: the static list is the fallback.
FormatCapabilities probeFormats(const std::string& appVersion, bool images, bool videos);
// Makes the lists the gate of this run; a missing list gates with the static list.
void applyFormatCapabilities(const FormatCapabilities& capabilities);
// Probes when needsFormatProbe, then applies the lists. Returns true when saved changed and should be written.
bool prepareFormatCapabilities(std::optional<FormatCapabilities>& saved, const std::string& appVersion, bool images,
                               bool videos);
} // namespace xvista
