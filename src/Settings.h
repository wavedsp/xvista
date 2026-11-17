#pragma once
#include "FormatProbe.h"
#include "Media.h"
#include <array>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace xvista {
enum class AppTheme { System = 0, Light, Dark };
// Red is kept for settings compatibility with WVista; the menu offers Blue, Green, Purple and Grey.
enum class AccentScheme { Blue = 0, Green, Red, Purple, Grey };

struct WindowPlacement {
    double left = 0, top = 0, width = 1180, height = 780;
    bool maximized = true;
    bool valid() const;
};

constexpr int FolderTabCount = 3;
constexpr std::size_t MaxFolderMemory = 200;

// The file last selected in a folder, and its playback position for videos.
struct FolderMemory {
    MediaKind kind = MediaKind::Image;
    std::string folder;
    std::string file;
    double position = 0;
};

// Volume slider limit in percent. Above 100 GStreamer amplifies digitally, which
// helps quietly mastered clips; like VLC's 125%.
constexpr double MaxVolume = 125;

// How an image is sized until it is zoomed: Auto is 1:1 while the image fits the view and Fit otherwise.
enum class ImageSizing { Auto, Fit, Actual };

struct ViewerSettings {
    std::optional<std::string> lastFile;
    std::optional<std::string> lastFolder;
    MediaKind kind = MediaKind::Image;
    double position = 0;
    bool infoExpanded = false;
    ImageSizing sizing = ImageSizing::Auto;
    double sidebarWidth = 245;
    double volume = 75;
    bool muted = false;
    AppTheme theme = AppTheme::System;
    AccentScheme accent = AccentScheme::Blue;
    PlaybackMode mode = PlaybackMode::InOrder;
    bool hardwareDecoding = true;
    std::optional<WindowPlacement> imageWindow;
    std::optional<WindowPlacement> videoWindow;
    // Folder tabs per media kind; an empty folder means the default folder (see defaultFolder).
    std::array<std::string, FolderTabCount> imageTabs, videoTabs;
    int imageTab = 0, videoTab = 0;
    std::vector<FolderMemory> folderMemory; // Most recent first.
    // Detected extensions (FormatProbe.h); absent in older or hand-damaged files, which makes the next start probe.
    std::optional<FormatCapabilities> formatCapabilities;
};

// The XDG Pictures / Videos folder, or the home folder when it does not exist.
std::string defaultFolder(MediaKind kind);
std::array<std::string, FolderTabCount>& folderTabs(ViewerSettings& settings, MediaKind kind);
int& activeTab(ViewerSettings& settings, MediaKind kind);
// The tab's folder when it still exists, otherwise the default folder.
std::string tabFolder(const ViewerSettings& settings, MediaKind kind, int index);
// Remembers file as its folder's selection. The oldest entries beyond MaxFolderMemory are dropped, except tab folders.
void rememberFile(ViewerSettings& settings, MediaKind kind, const std::string& file, double position = 0);
const FolderMemory* recallFolder(const ViewerSettings& settings, MediaKind kind, const std::string& folder);

// settings.json in the settings directory (default ~/.local/share/<product>), shared by every process of a product.
class SettingsStore {
public:
    explicit SettingsStore(std::filesystem::path directory);
    // $XDG_DATA_HOME/name; Product::settingsDirectory supplies each product's name.
    static std::filesystem::path defaultDirectory(const std::string& name);
    const std::filesystem::path& directory() const { return directory_; }
    const std::filesystem::path& path() const { return path_; }
    ViewerSettings load() const;
    // Window placements not in changedWindows keep the value another instance saved most recently.
    void save(ViewerSettings& settings, const std::set<MediaKind>* changedWindows = nullptr) const;

private:
    ViewerSettings read() const;
    std::filesystem::path directory_;
    std::filesystem::path path_;
};
} // namespace xvista
