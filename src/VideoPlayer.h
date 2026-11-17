#pragma once
#include "Metadata.h"
#include <gdk/gdk.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

typedef struct _GstElement GstElement;
typedef struct _GstMessage GstMessage;
typedef struct _GstBus GstBus;

namespace xvista {
struct VideoState {
    std::string path;
    bool loaded = false, paused = false, ended = false;
    double position = 0, duration = 0;
    std::string description, color, decoder, audio;
    bool hardware = false;
};

struct SubtitleTrack {
    int id = 0;
    std::string title, language;
    bool external = false, selected = false;
};

// GStreamer playbin rendering through gtk4paintablesink, or into RGBA textures as a fallback. All methods and callbacks
// run on the GLib main thread; the default main context must be iterated for state changes, frames and errors to be
// delivered.
class VideoPlayer {
public:
    explicit VideoPlayer(bool hardwareDecoding = true, bool headless = false);
    ~VideoPlayer();
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    std::function<void(GdkTexture*)> onFrame; // nullptr clears the picture. Not used when paintable() is set.
    // The GTK sink's paintable, which updates itself with each frame; nullptr when frames arrive through onFrame.
    GdkPaintable* paintable() const { return paintable_; }
    std::function<void(const std::string&)> onError;

    VideoState state() const;
    void open(const std::string& path, bool paused = false, double position = 0);
    void stop();
    void pause(); // Toggles pause.
    void play();
    void seek(double seconds, bool absolute = false);
    void setVolume(double volume);
    double volume() const;
    void setMuted(bool muted);
    void frameStep(bool backwards = false);
    void setHardwareDecoding(bool enabled);

    std::vector<SubtitleTrack> subtitleTracks() const;
    int subtitleCount() const;
    bool subtitlesVisible() const;
    void setSubtitlesVisible(bool visible);
    void selectSubtitle(int id);
    // Reopens the current file at the current position with an external subtitle file.
    void addSubtitle(const std::string& path);
    std::string externalSubtitle() const { return subtitlePath_; }

    std::vector<MediaDetail> readMetadata() const;

    struct Shared;

private:
    static int busCallback(GstBus*, GstMessage* message, void* self);
    void handle(GstMessage* message);
    void readStreamInfo();
    void startPipeline(double position, bool paused);
    void sendStep();

    GstElement* playbin_ = nullptr;
    GdkPaintable* paintable_ = nullptr;
    unsigned busWatch_ = 0;
    std::shared_ptr<Shared> shared_;
    VideoState state_;
    std::string subtitlePath_;
    double startPosition_ = 0;
    bool startSeekPending_ = false;
    bool startDone_ = false;
    int pendingSteps_ = 0;
    bool stopped_ = true;
    std::vector<MediaDetail> containerTags_;
};

// Picks the sidecar subtitle that WVista/mpv "sub-auto=exact" would load: same stem with .srt, .ass or .ssa.
std::string sidecarSubtitle(const std::string& videoPath);
} // namespace xvista
