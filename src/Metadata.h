#pragma once
#include "Media.h"
#include <string>
#include <vector>

namespace xvista {
struct MediaDetail {
    std::string name;
    std::string value;
};

// Image format, stored size, orientation, and EXIF/IPTC/XMP fields. Metadata fields need libgexiv2 at run time
// (loaded on demand); without it only the basic image fields are listed.
std::vector<MediaDetail> readImageMetadata(const std::string& path, const CancelToken* cancel = nullptr);
// "File / Path", "File / Size" and "File / Modified" rows shown above the media fields.
std::vector<MediaDetail> fileDetails(const std::string& path);
} // namespace xvista
