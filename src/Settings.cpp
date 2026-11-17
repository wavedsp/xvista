#include "Settings.h"
#include <nlohmann/json.hpp>
#include <glib.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

namespace xvista {
using nlohmann::json;

namespace {
class FileLock {
public:
    explicit FileLock(const std::filesystem::path& path)
    {
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) throw std::runtime_error("Cannot open the settings lock " + path.string());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            if (std::chrono::steady_clock::now() >= deadline) {
                ::close(fd_);
                throw std::runtime_error("Another instance is still saving these settings. Try again.");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    ~FileLock() { ::flock(fd_, LOCK_UN); ::close(fd_); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

private:
    int fd_ = -1;
};

std::string invalid(const std::filesystem::path& path) { return "Invalid viewer settings: " + path.string(); }

double number(const json& document, const char* key, double fallback, const std::filesystem::path& path)
{
    if (!document.contains(key) || document[key].is_null()) return fallback;
    if (!document[key].is_number()) throw std::runtime_error(invalid(path));
    return document[key].get<double>();
}

bool flag(const json& document, const char* key, bool fallback, const std::filesystem::path& path)
{
    if (!document.contains(key) || document[key].is_null()) return fallback;
    if (!document[key].is_boolean()) throw std::runtime_error(invalid(path));
    return document[key].get<bool>();
}

int enumeration(const json& document, const char* key, int fallback, int count, const std::filesystem::path& path)
{
    if (!document.contains(key) || document[key].is_null()) return fallback;
    if (!document[key].is_number_integer()) throw std::runtime_error(invalid(path));
    const int value = document[key].get<int>();
    if (value < 0 || value >= count) throw std::runtime_error(invalid(path));
    return value;
}

std::optional<std::string> text(const json& document, const char* key, const std::filesystem::path& path)
{
    if (!document.contains(key) || document[key].is_null()) return std::nullopt;
    if (!document[key].is_string()) throw std::runtime_error(invalid(path));
    return document[key].get<std::string>();
}

std::optional<WindowPlacement> placement(const json& document, const char* key, const std::filesystem::path& path)
{
    if (!document.contains(key) || document[key].is_null()) return std::nullopt;
    const auto& value = document[key];
    if (!value.is_object()) throw std::runtime_error(invalid(path));
    WindowPlacement result;
    result.left = number(value, "Left", 0, path);
    result.top = number(value, "Top", 0, path);
    result.width = number(value, "Width", 0, path);
    result.height = number(value, "Height", 0, path);
    result.maximized = flag(value, "Maximized", false, path);
    if (!result.valid()) throw std::runtime_error(invalid(path));
    return result;
}

json placementJson(const std::optional<WindowPlacement>& value)
{
    if (!value) return nullptr;
    return {{"Left", value->left}, {"Top", value->top}, {"Width", value->width}, {"Height", value->height},
            {"Maximized", value->maximized}};
}

json optionalText(const std::optional<std::string>& value) { return value ? json(*value) : json(nullptr); }

json memoryJson(const std::vector<FolderMemory>& memory)
{
    json result = json::array();
    for (const auto& item : memory)
        result.push_back({{"Kind", static_cast<int>(item.kind)}, {"Folder", item.folder}, {"File", item.file}, {"Position", item.position}});
    return result;
}

// Unlike the other keys, a damaged object is ignored rather than rejected: the next start probes again.
std::optional<FormatCapabilities> capabilities(const json& document)
{
    const auto found = document.find("FormatCapabilities");
    if (found == document.end() || !found->is_object()) return std::nullopt;
    const auto version = found->find("ProbeVersion"), app = found->find("AppVersion");
    if (version == found->end() || !version->is_number_integer() || app == found->end() || !app->is_string())
        return std::nullopt;
    FormatCapabilities result;
    result.probeVersion = version->get<int>();
    result.appVersion = app->get<std::string>();
    const auto list = [&](const char* key, const std::vector<std::string>& candidates, std::optional<std::vector<std::string>>& out) {
        const auto item = found->find(key);
        if (item == found->end() || item->is_null()) return true;
        if (!item->is_array()) return false;
        std::vector<std::string> extensions;
        for (const auto& extension : *item) {
            if (!extension.is_string()) return false;
            extensions.push_back(extension.get<std::string>());
        }
        // Only candidates can be enabled, whatever the file says.
        auto normalized = normalizeExtensions(extensions);
        for (const auto& extension : normalized)
            if (std::find(candidates.begin(), candidates.end(), extension) == candidates.end()) return false;
        if (normalized.empty()) return false;
        out = std::move(normalized);
        return true;
    };
    if (!list("ImageExtensions", ImageCandidates, result.imageExtensions) ||
        !list("VideoExtensions", VideoCandidates, result.videoExtensions))
        return std::nullopt;
    return result;
}

json capabilitiesJson(const std::optional<FormatCapabilities>& value)
{
    if (!value) return nullptr;
    json result = {{"ProbeVersion", value->probeVersion}, {"AppVersion", value->appVersion}};
    if (value->imageExtensions) result["ImageExtensions"] = *value->imageExtensions;
    if (value->videoExtensions) result["VideoExtensions"] = *value->videoExtensions;
    return result;
}
} // namespace

std::string defaultFolder(MediaKind kind)
{
    const gchar* special = g_get_user_special_dir(kind == MediaKind::Image ? G_USER_DIRECTORY_PICTURES : G_USER_DIRECTORY_VIDEOS);
    std::error_code error;
    if (special && std::filesystem::is_directory(special, error)) return special;
    const auto named = std::filesystem::path(g_get_home_dir()) / (kind == MediaKind::Image ? "Pictures" : "Videos");
    if (std::filesystem::is_directory(named, error)) return named.string();
    return g_get_home_dir();
}

std::array<std::string, FolderTabCount>& folderTabs(ViewerSettings& settings, MediaKind kind)
{
    return kind == MediaKind::Image ? settings.imageTabs : settings.videoTabs;
}

int& activeTab(ViewerSettings& settings, MediaKind kind) { return kind == MediaKind::Image ? settings.imageTab : settings.videoTab; }

std::string tabFolder(const ViewerSettings& settings, MediaKind kind, int index)
{
    const auto& tabs = kind == MediaKind::Image ? settings.imageTabs : settings.videoTabs;
    const auto& folder = tabs[static_cast<std::size_t>(std::clamp(index, 0, FolderTabCount - 1))];
    std::error_code error;
    if (!folder.empty() && std::filesystem::is_directory(folder, error)) return folder;
    return defaultFolder(kind);
}

void rememberFile(ViewerSettings& settings, MediaKind kind, const std::string& file, double position)
{
    const auto folder = std::filesystem::path(file).parent_path().string();
    auto& memory = settings.folderMemory;
    memory.erase(std::remove_if(memory.begin(), memory.end(),
                                [&](const FolderMemory& item) { return item.kind == kind && item.folder == folder; }),
                 memory.end());
    memory.insert(memory.begin(), {kind, folder, file, std::isfinite(position) ? std::max(0.0, position) : 0.0});
    const auto isTab = [&](const FolderMemory& item) {
        const auto& tabs = item.kind == MediaKind::Image ? settings.imageTabs : settings.videoTabs;
        return std::find(tabs.begin(), tabs.end(), item.folder) != tabs.end();
    };
    for (std::size_t i = memory.size(); i-- > 0 && memory.size() > MaxFolderMemory;)
        if (!isTab(memory[i])) memory.erase(memory.begin() + static_cast<std::ptrdiff_t>(i));
}

const FolderMemory* recallFolder(const ViewerSettings& settings, MediaKind kind, const std::string& folder)
{
    for (const auto& item : settings.folderMemory)
        if (item.kind == kind && item.folder == folder) return &item;
    return nullptr;
}

bool WindowPlacement::valid() const
{
    return std::isfinite(left) && std::isfinite(top) && std::isfinite(width) && std::isfinite(height) &&
           std::abs(left) <= 1'000'000 && std::abs(top) <= 1'000'000 && width >= 900 && width <= 32768 &&
           height >= 550 && height <= 32768;
}

SettingsStore::SettingsStore(std::filesystem::path directory) : directory_(std::filesystem::absolute(std::move(directory)))
{
    std::filesystem::create_directories(directory_);
    path_ = directory_ / "settings.json";
}

std::filesystem::path SettingsStore::defaultDirectory(const std::string& name)
{
    const auto directory = std::filesystem::path(g_get_user_data_dir()) / name;
    // Move settings from the pre-XDG location (~/.xvista for XVista 1.0) once.
    const auto legacy = std::filesystem::path(g_get_home_dir()) / ("." + name);
    std::error_code error;
    if (std::filesystem::is_directory(legacy, error) && !std::filesystem::exists(directory, error)) {
        std::filesystem::create_directories(directory.parent_path(), error);
        std::filesystem::rename(legacy, directory, error);
        if (error) {
            std::filesystem::copy(legacy, directory, std::filesystem::copy_options::recursive, error);
            if (!error) std::filesystem::remove_all(legacy, error);
        }
    }
    return directory;
}

ViewerSettings SettingsStore::load() const
{
    FileLock lock(directory_ / "settings.lock");
    return read();
}

ViewerSettings SettingsStore::read() const
{
    ViewerSettings settings;
    std::error_code error;
    if (!std::filesystem::exists(path_, error)) return settings;
    std::ifstream input(path_, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path_.string());
    json document;
    try { document = json::parse(input); }
    catch (const json::exception& failure) { throw std::runtime_error(invalid(path_) + "\n" + failure.what()); }
    if (!document.is_object()) throw std::runtime_error("Empty settings document: " + path_.string());
    settings.lastFile = text(document, "LastFile", path_);
    settings.lastFolder = text(document, "LastFolder", path_);
    settings.kind = static_cast<MediaKind>(enumeration(document, "Kind", 0, 2, path_));
    settings.position = number(document, "Position", 0, path_);
    settings.infoExpanded = flag(document, "InfoExpanded", false, path_);
    // ImageSizing replaced ActualSize, which is still written for older versions.
    const bool actualSize = flag(document, "ActualSize", false, path_);
    settings.sizing = static_cast<ImageSizing>(enumeration(document, "ImageSizing",
        static_cast<int>(actualSize ? ImageSizing::Actual : ImageSizing::Auto), 3, path_));
    settings.sidebarWidth = number(document, "SidebarWidth", 245, path_);
    settings.volume = number(document, "Volume", 75, path_);
    settings.muted = flag(document, "Muted", false, path_);
    settings.theme = static_cast<AppTheme>(enumeration(document, "Theme", 0, 3, path_));
    settings.accent = static_cast<AccentScheme>(enumeration(document, "Accent", 0, 5, path_));
    settings.mode = static_cast<PlaybackMode>(enumeration(document, "Mode", 1, 6, path_));
    settings.hardwareDecoding = flag(document, "HardwareDecoding", true, path_);
    settings.imageWindow = placement(document, "ImageWindow", path_);
    settings.videoWindow = placement(document, "VideoWindow", path_);
    for (const auto kind : {MediaKind::Image, MediaKind::Video}) {
        const char* key = kind == MediaKind::Image ? "ImageTabs" : "VideoTabs";
        if (!document.contains(key) || document[key].is_null()) continue;
        const auto& tabs = document[key];
        if (!tabs.is_array() || tabs.size() > FolderTabCount) throw std::runtime_error(invalid(path_));
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            if (!tabs[i].is_null() && !tabs[i].is_string()) throw std::runtime_error(invalid(path_));
            folderTabs(settings, kind)[i] = tabs[i].is_string() ? tabs[i].get<std::string>() : "";
        }
    }
    settings.imageTab = enumeration(document, "ImageTab", 0, FolderTabCount, path_);
    settings.videoTab = enumeration(document, "VideoTab", 0, FolderTabCount, path_);
    if (document.contains("FolderMemory") && !document["FolderMemory"].is_null()) {
        const auto& memory = document["FolderMemory"];
        if (!memory.is_array()) throw std::runtime_error(invalid(path_));
        for (const auto& item : memory) {
            if (!item.is_object()) throw std::runtime_error(invalid(path_));
            const auto folder = text(item, "Folder", path_), file = text(item, "File", path_);
            if (!folder || !file) throw std::runtime_error(invalid(path_));
            const double position = number(item, "Position", 0, path_);
            settings.folderMemory.push_back({static_cast<MediaKind>(enumeration(item, "Kind", 0, 2, path_)), *folder, *file,
                                             std::isfinite(position) ? std::max(0.0, position) : 0.0});
            if (settings.folderMemory.size() >= MaxFolderMemory) break;
        }
    } else if (settings.lastFolder) {
        // Settings from before folder tabs: the last folder becomes the first tab of its kind.
        folderTabs(settings, settings.kind)[0] = *settings.lastFolder;
        activeTab(settings, settings.kind) = 0;
        if (settings.lastFile && std::filesystem::path(*settings.lastFile).parent_path() == *settings.lastFolder)
            settings.folderMemory.push_back({settings.kind, *settings.lastFolder, *settings.lastFile, std::max(0.0, settings.position)});
    }
    if (!std::isfinite(settings.volume) || !std::isfinite(settings.position) || !std::isfinite(settings.sidebarWidth))
        throw std::runtime_error(invalid(path_));
    settings.volume = std::clamp(settings.volume, 0.0, MaxVolume);
    settings.position = std::max(0.0, settings.position);
    settings.sidebarWidth = std::clamp(settings.sidebarWidth, 170.0, 480.0);
    settings.formatCapabilities = capabilities(document);
    return settings;
}

void SettingsStore::save(ViewerSettings& settings, const std::set<MediaKind>* changedWindows) const
{
    FileLock lock(directory_ / "settings.lock");
    std::error_code error;
    if (changedWindows && std::filesystem::exists(path_, error)) {
        const auto latest = read();
        if (!changedWindows->count(MediaKind::Image)) settings.imageWindow = latest.imageWindow;
        if (!changedWindows->count(MediaKind::Video)) settings.videoWindow = latest.videoWindow;
    }
    const json document = {
        {"LastFile", optionalText(settings.lastFile)},
        {"LastFolder", optionalText(settings.lastFolder)},
        {"Kind", static_cast<int>(settings.kind)},
        {"Position", settings.position},
        {"InfoExpanded", settings.infoExpanded},
        {"ActualSize", settings.sizing == ImageSizing::Actual},
        {"ImageSizing", static_cast<int>(settings.sizing)},
        {"SidebarWidth", settings.sidebarWidth},
        {"Volume", settings.volume},
        {"Muted", settings.muted},
        {"Theme", static_cast<int>(settings.theme)},
        {"Accent", static_cast<int>(settings.accent)},
        {"Mode", static_cast<int>(settings.mode)},
        {"HardwareDecoding", settings.hardwareDecoding},
        {"ImageWindow", placementJson(settings.imageWindow)},
        {"VideoWindow", placementJson(settings.videoWindow)},
        {"ImageTabs", settings.imageTabs},
        {"VideoTabs", settings.videoTabs},
        {"ImageTab", settings.imageTab},
        {"VideoTab", settings.videoTab},
        {"FolderMemory", memoryJson(settings.folderMemory)},
        {"FormatCapabilities", capabilitiesJson(settings.formatCapabilities)}};
    std::ostringstream name;
    name << "settings.json." << std::hex << std::random_device{}() << std::random_device{}() << ".tmp";
    const auto temporary = directory_ / name.str();
    try {
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            output << document.dump(2) << '\n';
            output.flush();
            if (!output) throw std::runtime_error("Cannot write " + temporary.string());
        }
        std::filesystem::rename(temporary, path_);
    } catch (...) {
        std::filesystem::remove(temporary, error);
        throw;
    }
}
} // namespace xvista
