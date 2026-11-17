#include "Media.h"
#include <glib.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace xvista {
const std::vector<std::string> ImageExtensions = {".jpg", ".jpeg", ".jpe", ".heic", ".heif", ".png", ".bmp", ".webp",
                                                  ".avif", ".gif", ".tif", ".tiff", ".jxl", ".hdr", ".exr"};
const std::vector<std::string> VideoExtensions = {".mp4", ".m4v", ".mov", ".wmv", ".avi", ".mkv",
                                                  ".webm", ".mpg", ".mpeg", ".ts", ".m2ts", ".mts"};

namespace {
using ExtensionList = std::shared_ptr<const std::vector<std::string>>;

std::mutex supportedLock;
ExtensionList supportedImages = std::make_shared<const std::vector<std::string>>(ImageExtensions);
ExtensionList supportedVideos = std::make_shared<const std::vector<std::string>>(VideoExtensions);

std::string lowerAscii(std::string text)
{
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

bool contains(const std::vector<std::string>& list, const std::string& extension)
{
    return std::find(list.begin(), list.end(), extension) != list.end();
}

std::pair<ExtensionList, ExtensionList> supportedLists()
{
    std::lock_guard<std::mutex> lock(supportedLock);
    return {supportedImages, supportedVideos};
}

std::optional<MediaKind> kindIn(const std::vector<std::string>& images, const std::vector<std::string>& videos,
                                const std::filesystem::path& path)
{
    const auto extension = lowerAscii(path.extension().string());
    if (extension.empty()) return std::nullopt;
    if (contains(images, extension)) return MediaKind::Image;
    if (contains(videos, extension)) return MediaKind::Video;
    return std::nullopt;
}
} // namespace

std::vector<std::string> supportedExtensions(MediaKind kind)
{
    const auto lists = supportedLists();
    return kind == MediaKind::Image ? *lists.first : *lists.second;
}

void setSupportedExtensions(MediaKind kind, std::vector<std::string> extensions)
{
    auto list = std::make_shared<const std::vector<std::string>>(std::move(extensions));
    std::lock_guard<std::mutex> lock(supportedLock);
    (kind == MediaKind::Image ? supportedImages : supportedVideos) = std::move(list);
}

std::optional<MediaKind> mediaKind(const std::filesystem::path& path)
{
    const auto lists = supportedLists();
    return kindIn(*lists.first, *lists.second, path);
}

std::optional<MediaKind> knownMediaKind(const std::filesystem::path& path)
{
    if (const auto kind = mediaKind(path)) return kind;
    return kindIn(ImageExtensions, VideoExtensions, path);
}

std::string timeText(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0) return "0:00";
    const auto total = static_cast<long long>(std::floor(seconds));
    char buffer[48];
    if (total >= 3600) std::snprintf(buffer, sizeof buffer, "%lld:%02lld:%02lld", total / 3600, total / 60 % 60, total % 60);
    else std::snprintf(buffer, sizeof buffer, "%lld:%02lld", total / 60, total % 60);
    return buffer;
}

int naturalCompare(const std::string& first, const std::string& second)
{
    const char* a = first.c_str();
    const char* b = second.c_str();
    const bool validA = g_utf8_validate(a, -1, nullptr), validB = g_utf8_validate(b, -1, nullptr);
    while (*a && *b) {
        if (isDigit(*a) && isDigit(*b)) {
            while (*a == '0' && isDigit(a[1])) ++a;
            while (*b == '0' && isDigit(b[1])) ++b;
            const char* endA = a;
            const char* endB = b;
            while (isDigit(*endA)) ++endA;
            while (isDigit(*endB)) ++endB;
            if (endA - a != endB - b) return endA - a < endB - b ? -1 : 1;
            for (; a < endA; ++a, ++b) if (*a != *b) return *a < *b ? -1 : 1;
            continue;
        }
        gunichar ca, cb;
        if (validA) { ca = g_unichar_tolower(g_utf8_get_char(a)); a = g_utf8_next_char(a); }
        else ca = static_cast<unsigned char>(*a++);
        if (validB) { cb = g_unichar_tolower(g_utf8_get_char(b)); b = g_utf8_next_char(b); }
        else cb = static_cast<unsigned char>(*b++);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (*a || *b) return *a ? 1 : -1;
    const int ordinal = first.compare(second);
    return ordinal < 0 ? -1 : ordinal > 0 ? 1 : 0;
}

std::optional<std::string> resumeTarget(const std::vector<std::string>& files, const std::optional<std::string>& remembered)
{
    if (files.empty()) return std::nullopt;
    if (!remembered) return files.front();
    if (std::find(files.begin(), files.end(), *remembered) != files.end()) return *remembered;
    const auto name = std::filesystem::path(*remembered).filename().string();
    for (const auto& file : files)
        if (naturalCompare(std::filesystem::path(file).filename().string(), name) > 0) return file;
    return files.back();
}

FolderView readFolder(const std::filesystem::path& input, MediaKind kind, const CancelToken* cancel)
{
    namespace fs = std::filesystem;
    const auto path = fs::absolute(input).lexically_normal();
    auto normal = path.string();
    if (normal.size() > 1 && normal.back() == '/') normal.pop_back();
    std::vector<FolderEntry> directories, files;
    const auto lists = supportedLists();
    for (const auto& entry : fs::directory_iterator(normal)) {
        if (cancel) cancel->check();
        const auto name = entry.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        std::error_code error;
        if (entry.is_directory(error)) directories.push_back({entry.path().string(), name, true, false});
        else if (kindIn(*lists.first, *lists.second, name) == kind) files.push_back({entry.path().string(), name, false, false});
    }
    const auto order = [](const FolderEntry& x, const FolderEntry& y) { return naturalCompare(x.name, y.name) < 0; };
    std::sort(directories.begin(), directories.end(), order);
    std::sort(files.begin(), files.end(), order);
    FolderView view;
    view.path = normal;
    view.kind = kind;
    const auto parent = fs::path(normal).parent_path();
    if (normal != "/" && !parent.empty()) view.entries.push_back({parent.string(), "..", true, true});
    view.entries.insert(view.entries.end(), directories.begin(), directories.end());
    view.entries.insert(view.entries.end(), files.begin(), files.end());
    for (const auto& file : files) view.files.push_back(file.path);
    if (cancel) cancel->check();
    return view;
}

void NavigationOrder::reset()
{
    history_.clear();
    bag_.clear();
    historyIndex_ = -1;
    shuffleStarted_ = false;
}

void NavigationOrder::select(const std::string& path)
{
    if (historyIndex_ >= 0 && history_[static_cast<std::size_t>(historyIndex_)] == path) return;
    history_.resize(static_cast<std::size_t>(historyIndex_ + 1));
    history_.push_back(path);
    historyIndex_ = static_cast<int>(history_.size()) - 1;
    bag_.erase(std::remove(bag_.begin(), bag_.end(), path), bag_.end());
}

std::optional<std::string> NavigationOrder::next(const std::vector<std::string>& files, const std::string& current,
                                                 PlaybackMode mode, bool ended)
{
    const auto contains = [&](const std::string& path) { return std::find(files.begin(), files.end(), path) != files.end(); };
    if (files.empty() || (ended && mode == PlaybackMode::SingleFile)) return std::nullopt;
    if (ended && mode == PlaybackMode::RepeatOne) return current;
    if (lastMode_ != mode) { bag_.clear(); shuffleStarted_ = false; lastMode_ = mode; }
    if (mode == PlaybackMode::Shuffle || mode == PlaybackMode::Random) {
        while (historyIndex_ + 1 < static_cast<int>(history_.size())) {
            const auto& path = history_[static_cast<std::size_t>(++historyIndex_)];
            if (contains(path)) return path;
        }
    }
    std::string chosen;
    if (mode == PlaybackMode::Shuffle) {
        bag_.erase(std::remove_if(bag_.begin(), bag_.end(), [&](const std::string& p) { return !contains(p); }), bag_.end());
        if (bag_.empty()) {
            for (const auto& file : files) if (shuffleStarted_ || file != current) bag_.push_back(file);
            std::shuffle(bag_.begin(), bag_.end(), random_);
            shuffleStarted_ = true;
            if (bag_.empty()) bag_.push_back(files.front());
            if (bag_.size() > 1 && bag_[0] == current) std::swap(bag_[0], bag_[1]);
        }
        chosen = bag_.front();
        bag_.erase(bag_.begin());
    } else if (mode == PlaybackMode::Random) {
        std::vector<std::string> candidates;
        for (const auto& file : files) if (file != current) candidates.push_back(file);
        if (candidates.empty()) chosen = files.front();
        else chosen = candidates[std::uniform_int_distribution<std::size_t>(0, candidates.size() - 1)(random_)];
    } else {
        const auto found = std::find(files.begin(), files.end(), current);
        const long index = found == files.end() ? -1 : static_cast<long>(found - files.begin());
        if (index + 1 >= static_cast<long>(files.size()) && ended && mode == PlaybackMode::InOrder) return std::nullopt;
        chosen = files[static_cast<std::size_t>(index + 1) % files.size()];
    }
    select(chosen);
    return chosen;
}

std::optional<std::string> NavigationOrder::previous(const std::vector<std::string>& files, const std::string& current,
                                                     PlaybackMode mode)
{
    if (files.empty()) return std::nullopt;
    if (mode == PlaybackMode::Shuffle || mode == PlaybackMode::Random) {
        while (historyIndex_ > 0) {
            const auto& path = history_[static_cast<std::size_t>(--historyIndex_)];
            if (std::find(files.begin(), files.end(), path) != files.end()) return path;
        }
        return current.empty() ? files.front() : current;
    }
    const auto found = std::find(files.begin(), files.end(), current);
    const long index = current.empty() || found == files.end() ? 0 : static_cast<long>(found - files.begin());
    const auto count = static_cast<long>(files.size());
    const auto chosen = files[static_cast<std::size_t>((index - 1 + count) % count)];
    select(chosen);
    return chosen;
}
} // namespace xvista
