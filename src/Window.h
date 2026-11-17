#pragma once
#include "ImageLoader.h"
#include "ImagePicture.h"
#include "Media.h"
#include "Product.h"
#include "Settings.h"
#include "VideoPlayer.h"
#include <gtkmm.h>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <thread>

namespace xvista {
// The WVista main window: folder panel, image/video view, controls panel, menu and status bar.
class Window : public Gtk::ApplicationWindow {
public:
    Window(const Glib::RefPtr<Gtk::Application>& application, SettingsStore store, ViewerSettings settings,
           std::optional<std::string> initialPath, std::filesystem::path executable);
    ~Window() override;

private:
    using Completion = std::function<void()>;
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void buildMenu(const Glib::RefPtr<Gtk::Application>& application);
    void buildFolderPanel();
    void buildView();
    void buildControls();
    void buildStatusBar();
    void applyAppearance();
    bool isDark() const;

    // Folder and media loading (WVista OpenPathAsync, BrowseAsync, OpenMediaAsync).
    void start(const std::function<void()>& operation);
    void openPath(const std::string& path, bool restore = false);
    // autoSelect resumes the folder's remembered file (or the first one) unless then opens a file. fromChild (going up)
    // keeps the current file shown and selects the folder that was left.
    void browse(const std::string& path, MediaKind kind, bool autoSelect = true, Completion then = {},
                std::optional<std::string> fromChild = std::nullopt);
    void resumeFolder();
    void rememberCurrent();
    void switchTab(int index);
    void switchKind(MediaKind kind);
    void updateTabs();
    void openMedia(const std::string& path, bool paused = false, double position = 0);
    void showImage(const std::shared_ptr<const ImageFrame>& frame, const std::string& path);
    std::pair<int, int> previewSize() const;
    void queuePrefetch(const std::string& path, std::pair<int, int> size);
    void ensurePlayer();
    void showError(const std::string& message);
    // Sizes the picture for the sizing mode or zoom and updates the sizing buttons.
    void setImageSizing();
    double surfaceScale() const;
    // Image scales are in device pixels per original image pixel.
    double fitScale() const;
    double displayScale() const;
    bool scrolling() const;
    bool pannable() const;
    // Zooms around a point of imageScroll_, or its centre, keeping the image point under it in place.
    void zoomBy(double factor, std::optional<std::pair<double, double>> anchor = std::nullopt);
    void pan(int dx, int dy);
    void scrollImageTo(double x, double y);
    void applyPendingScroll();
    void updateSizingControls();
    void loadDetail();
    void refreshBindings();
    void rebuildEntries();
    void selectEntry(const std::string& path);
    void setMessage(const std::string& text);

    // Playback (MainWindow.Playback.cs).
    bool poll();
    void navigate(bool next, bool ended = false);
    void seekBy(double seconds);
    void playPause();
    void stop();
    void stepFrame(bool backwards);
    void moveVideo(bool backwards);
    void finishSeek();
    void cancelSeek();
    void toggleMute();
    void setSizing(ImageSizing sizing);
    void loadSubtitles();
    void setPlayIcon(bool playing);
    void setPlaybackState(const std::string& text);
    bool isVideo(const std::optional<std::string>& path) const;
    bool isImage(const std::optional<std::string>& path) const;

    // Subtitles (MainWindow.Subtitles.cs).
    void updateSubtitleControls();
    void setSubtitlesVisible(bool visible);
    void showSubtitleTracks();
    void updateTransportLayout();

    // Metadata (MainWindow.Metadata.cs).
    void resetMetadata(const std::optional<std::string>& path = std::nullopt);
    void ensureMetadata();
    void showMetadata(const std::string& path, const std::vector<MediaDetail>& details);

    // Window state (MainWindow.Window.cs).
    void rememberPlacement();
    void restorePlacement();
    void enterFullscreen();
    void exitFullscreen();
    void toggleFullscreen();
    void toggleFullscreenControls();
    void clickVideo();
    void toggleInfo();
    void updateInfoVisibility();
    void clampSidebar();
    bool closeRequested();

    bool onKey(guint key, Gdk::ModifierType state);
    void openFileDialog();
    void openFolderDialog();
    void newWindow();
    void showInFileManager();
    void registerAssociations();
    void helpTopics();
    void about();
    // Options > Detect Supported Formats: probes again, saves, applies and lists the result.
    void detectFormats();
    // A modal message that leaves the file on screen, and its playback, untouched.
    void showNotice(const std::string& message);
    void setStatus(const std::string& text);
    std::shared_ptr<Gtk::Window> dialog(const std::string& title, int width, int height = -1);
    void background(std::function<Completion()> work);
    void reapWorkers();

    const Product& product_ = Product::current();
    SettingsStore store_;
    ViewerSettings settings_;
    std::optional<std::string> initialPath_;
    std::filesystem::path executable_;
    ImageLoader images_;
    NavigationOrder order_;
    std::unique_ptr<VideoPlayer> player_;
    std::optional<FolderView> folder_;
    std::shared_ptr<const ImageFrame> currentImage_;
    // The frame on screen: currentImage_, or a sharper decode loaded for a zoom.
    std::shared_ptr<const ImageFrame> shownImage_;
    std::optional<double> zoom_;
    std::optional<std::pair<double, double>> pendingScroll_;
    std::pair<double, double> pointer_{0, 0}, dragScroll_{0, 0};
    bool dragging_ = false, dragMoved_ = false;
    double pinchScale_ = 1;
    std::string detailKey_;
    std::optional<std::string> currentPath_;
    std::string playbackState_ = "Stopped";
    CancelPtr folderCancel_ = std::make_shared<CancelToken>();
    CancelPtr mediaCancel_ = std::make_shared<CancelToken>();
    CancelPtr prefetchCancel_ = std::make_shared<CancelToken>();
    CancelPtr metadataCancel_ = std::make_shared<CancelToken>();
    std::string prefetchKey_;
    std::optional<std::string> metadataPath_, metadataIdentity_;
    bool selecting_ = false, updating_ = false, seeking_ = false, closing_ = false, eofHandled_ = false;
    bool subtitlesShown_ = true, pendingMaximized_ = false, entryMenuParented_ = false;
    bool slideShow_ = false, mediaFailed_ = false, fullscreen_ = false, systemDark_ = false;
    std::chrono::steady_clock::time_point slideDue_;
    std::optional<std::chrono::steady_clock::time_point> resizeDue_;
    int viewWidth_ = 0, viewHeight_ = 0;
    std::pair<int, int> loadedSize_{0, 0};
    MediaKind windowKind_ = MediaKind::Image;
    std::set<MediaKind> changedWindows_;
    std::string systemTheme_;
    std::optional<std::string> subtitlePath_;
    int subtitleTrackCount_ = -1;
    std::vector<SubtitleTrack> subtitleTracks_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    std::vector<Worker> workers_;
    std::vector<std::shared_ptr<Gtk::Window>> dialogs_;
    sigc::connection timer_;
    Glib::RefPtr<Gtk::CssProvider> appearance_;

    Gtk::Box root_{Gtk::Orientation::VERTICAL};
    Gtk::PopoverMenuBar* menuBar_ = nullptr;
    Gtk::Paned panels_{Gtk::Orientation::HORIZONTAL};
    Gtk::Box folderPanel_{Gtk::Orientation::VERTICAL};
    Gtk::Label folderHeading_;
    Gtk::Button imagesButton_{"Images"}, videosButton_{"Videos"};
    std::array<Gtk::ToggleButton, FolderTabCount> tabButtons_;
    std::array<Gtk::Label, FolderTabCount> tabLabels_;
    // The tab a pending switchTab browse becomes active on; the active tab changes only once its folder is read.
    std::optional<std::pair<MediaKind, int>> pendingTab_;
    Glib::RefPtr<Gtk::StringList> entryNames_;
    Glib::RefPtr<Gtk::SingleSelection> entrySelection_;
    Gtk::ListView entries_;
    Gtk::PopoverMenu entryMenu_;
    Gtk::Box rightColumn_{Gtk::Orientation::VERTICAL};
    Gtk::Overlay view_;
    Gtk::Box viewport_{Gtk::Orientation::VERTICAL};
    Gtk::Box fullscreenControls_{Gtk::Orientation::VERTICAL};
    Gtk::Label message_;
    Gtk::ScrolledWindow imageScroll_;
    ImagePicture photo_;
    Gtk::Picture video_;
    Gtk::Box controlsDock_{Gtk::Orientation::VERTICAL};
    Gtk::Box controls_{Gtk::Orientation::VERTICAL, 0};
    Gtk::Label fileHeading_, stateLabel_;
    Gtk::Button infoButton_;
    Gtk::Box infoLines_{Gtk::Orientation::VERTICAL, 4};
    Gtk::Label infoFormat_, infoColor_, infoAudio_, infoPath_;
    Gtk::Expander metadataExpander_{"EXIF / media metadata"};
    Gtk::Label metadataStatus_;
    Gtk::ScrolledWindow metadataScroll_;
    Gtk::Grid metadataGrid_;
    Gtk::Scale position_{Gtk::Orientation::HORIZONTAL};
    Gtk::Label clock_;
    Gtk::Box transportRow_{Gtk::Orientation::HORIZONTAL, 0}, transportWrap_{Gtk::Orientation::HORIZONTAL, 0};
    Gtk::Box transportButtons_{Gtk::Orientation::HORIZONTAL, 2};
    Gtk::Box playbackOptions_{Gtk::Orientation::HORIZONTAL, 2};
    Gtk::Button play_, subtitlesButton_{"CC"}, mute_;
    // The image sizing modes; the current one is shown pressed, none while zoomed.
    Gtk::ToggleButton autoSizeButton_{"Auto"}, actualSizeButton_{"1:1"}, fitButton_{"Fit"};
    Gtk::Label zoomLabel_;
    Gtk::MenuButton subtitleTracksButton_;
    Gtk::Scale volume_{Gtk::Orientation::HORIZONTAL};
    Gtk::Label volumeText_;
    Gtk::DropDown mode_;
    Gtk::Box statusBar_{Gtk::Orientation::HORIZONTAL, 8};
    Gtk::Label status_, folderSummary_;
    Glib::RefPtr<Gio::SimpleAction> autoAction_, fitAction_, actualAction_, zoomInAction_, zoomOutAction_, subtitlesAction_, hardwareAction_, themeAction_, accentAction_,
        trackAction_;
};
} // namespace xvista
