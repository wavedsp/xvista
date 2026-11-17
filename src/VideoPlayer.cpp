#include "VideoPlayer.h"
#include "Settings.h"
#include <gst/app/gstappsink.h>
#include <gst/audio/streamvolume.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <stdexcept>

namespace xvista {
namespace {
constexpr int FlagText = 1 << 2;

std::string formatNumber(double value)
{
    char text[32];
    std::snprintf(text, sizeof text, "%.3f", value);
    std::string result = text;
    while (!result.empty() && result.back() == '0') result.pop_back();
    if (!result.empty() && result.back() == '.') result.pop_back();
    return result;
}

std::string serialize(const GValue* value)
{
    if (G_VALUE_HOLDS_STRING(value)) return g_value_get_string(value) ? g_value_get_string(value) : "";
    if (G_VALUE_HOLDS(value, GST_TYPE_SAMPLE) || G_VALUE_HOLDS(value, GST_TYPE_BUFFER)) return "[Binary metadata]";
    gchar* text = gst_value_serialize(value);
    std::string result = text ? text : "";
    g_free(text);
    if (result.size() > 2000) result = result.substr(0, 2000) + "...";
    return result;
}

void appendTags(std::vector<MediaDetail>& rows, const GstTagList* tags, const std::string& prefix)
{
    if (!tags) return;
    for (int i = 0; i < gst_tag_list_n_tags(tags); ++i) {
        const gchar* name = gst_tag_list_nth_tag_name(tags, i);
        const guint count = gst_tag_list_get_tag_size(tags, name);
        for (guint j = 0; j < count; ++j) {
            const GValue* value = gst_tag_list_get_value_index(tags, name, j);
            if (!value) continue;
            auto text = serialize(value);
            if (!text.empty()) rows.push_back({prefix + name, text});
        }
    }
}

void appendCaps(std::vector<MediaDetail>& rows, GstCaps* caps, const std::string& prefix)
{
    if (!caps || gst_caps_get_size(caps) == 0) return;
    const GstStructure* structure = gst_caps_get_structure(caps, 0);
    rows.push_back({prefix + "type", gst_structure_get_name(structure)});
    for (int i = 0; i < gst_structure_n_fields(structure); ++i) {
        const gchar* name = gst_structure_nth_field_name(structure, i);
        rows.push_back({prefix + name, serialize(gst_structure_get_value(structure, name))});
    }
}

std::string primariesName(GstVideoColorPrimaries primaries)
{
    switch (primaries) {
    case GST_VIDEO_COLOR_PRIMARIES_BT709: return "bt.709";
    case GST_VIDEO_COLOR_PRIMARIES_BT470M: return "bt.470m";
    case GST_VIDEO_COLOR_PRIMARIES_BT470BG: return "bt.601-625";
    case GST_VIDEO_COLOR_PRIMARIES_SMPTE170M: return "bt.601-525";
    case GST_VIDEO_COLOR_PRIMARIES_SMPTE240M: return "smpte240m";
    case GST_VIDEO_COLOR_PRIMARIES_BT2020: return "bt.2020";
    case GST_VIDEO_COLOR_PRIMARIES_SMPTERP431: return "dci-p3";
    case GST_VIDEO_COLOR_PRIMARIES_SMPTEEG432: return "display-p3";
    default: return "unknown";
    }
}

std::string transferName(GstVideoTransferFunction transfer)
{
    switch (transfer) {
    case GST_VIDEO_TRANSFER_BT709:
    case GST_VIDEO_TRANSFER_BT601:
    case GST_VIDEO_TRANSFER_BT2020_10:
    case GST_VIDEO_TRANSFER_BT2020_12: return "bt.1886";
    case GST_VIDEO_TRANSFER_SRGB: return "srgb";
    case GST_VIDEO_TRANSFER_GAMMA10: return "linear";
    case GST_VIDEO_TRANSFER_GAMMA22: return "gamma2.2";
    case GST_VIDEO_TRANSFER_GAMMA28: return "gamma2.8";
    case GST_VIDEO_TRANSFER_SMPTE2084: return "pq";
    case GST_VIDEO_TRANSFER_ARIB_STD_B67: return "hlg";
    default: return "unknown";
    }
}

std::string lower(std::string text)
{
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

struct MappedFrame {
    GstVideoFrame frame;
    GstSample* sample;
};

void freeMappedFrame(gpointer data)
{
    auto* mapped = static_cast<MappedFrame*>(data);
    gst_video_frame_unmap(&mapped->frame);
    gst_sample_unref(mapped->sample);
    delete mapped;
}

std::map<std::string, guint>& originalRanks()
{
    static std::map<std::string, guint> ranks;
    return ranks;
}
} // namespace

struct VideoPlayer::Shared {
    std::mutex lock;
    GstSample* pending = nullptr;
    bool scheduled = false;
    std::atomic<bool> alive {true};
    std::function<void(GdkTexture*)>* onFrame = nullptr;
    double lastPts = -1, frameDuration = 0;
    unsigned generation = 0;

    void clear()
    {
        std::lock_guard<std::mutex> guard(lock);
        if (pending) gst_sample_unref(pending);
        pending = nullptr;
        lastPts = -1;
        ++generation;
    }

    static GstFlowReturn deliver(std::shared_ptr<Shared> shared, GstSample* sample)
    {
        if (!sample) return GST_FLOW_OK;
        std::lock_guard<std::mutex> guard(shared->lock);
        if (shared->pending) gst_sample_unref(shared->pending);
        shared->pending = sample;
        if (!shared->scheduled && shared->alive) {
            shared->scheduled = true;
            g_idle_add_full(G_PRIORITY_DEFAULT, dispatch, new std::shared_ptr<Shared>(shared),
                            [](gpointer data) { delete static_cast<std::shared_ptr<Shared>*>(data); });
        }
        return GST_FLOW_OK;
    }

    // Records the shown frame's stream time and length; paused positions and backward frame steps use it.
    static void track(const std::shared_ptr<Shared>& shared, GstBuffer* buffer, const GstSegment* segment, const GstVideoInfo* info)
    {
        std::lock_guard<std::mutex> guard(shared->lock);
        if (GST_VIDEO_INFO_FPS_N(info) > 0)
            shared->frameDuration = static_cast<double>(GST_VIDEO_INFO_FPS_D(info)) / GST_VIDEO_INFO_FPS_N(info);
        else if (GST_BUFFER_DURATION_IS_VALID(buffer))
            shared->frameDuration = static_cast<double>(GST_BUFFER_DURATION(buffer)) / GST_SECOND;
        const GstClockTime pts = GST_BUFFER_PTS(buffer);
        guint64 stream = 0;
        if (segment && GST_CLOCK_TIME_IS_VALID(pts) && gst_segment_to_stream_time_full(segment, GST_FORMAT_TIME, pts, &stream) > 0) {
            double start = static_cast<double>(stream) / GST_SECOND;
            // The decoder clips a frame overlapping an accurate seek target to the segment start and shortens its
            // duration; its real start is its end minus one frame.
            const double length = GST_BUFFER_DURATION_IS_VALID(buffer) ? static_cast<double>(GST_BUFFER_DURATION(buffer)) / GST_SECOND : 0;
            if (length > 0 && shared->frameDuration > 0 && length < shared->frameDuration * 0.95)
                start = std::max(0.0, start + length - shared->frameDuration);
            shared->lastPts = start;
        }
    }

    // Buffer probe on the paintable sink's input: the sink draws the frames itself, so only their timing is recorded.
    static GstPadProbeReturn probe(GstPad* pad, GstPadProbeInfo* info, gpointer data)
    {
        GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        GstEvent* event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
        GstCaps* caps = gst_pad_get_current_caps(pad);
        GstVideoInfo video;
        gst_video_info_init(&video);
        if (caps) gst_video_info_from_caps(&video, caps);
        const GstSegment* segment = nullptr;
        if (event) gst_event_parse_segment(event, &segment);
        if (buffer) track(*static_cast<std::shared_ptr<Shared>*>(data), buffer, segment, &video);
        if (caps) gst_caps_unref(caps);
        if (event) gst_event_unref(event);
        return GST_PAD_PROBE_OK;
    }

    static gboolean dispatch(gpointer data)
    {
        auto shared = *static_cast<std::shared_ptr<Shared>*>(data);
        GstSample* sample = nullptr;
        {
            std::lock_guard<std::mutex> guard(shared->lock);
            sample = shared->pending;
            shared->pending = nullptr;
            shared->scheduled = false;
        }
        if (!sample) return G_SOURCE_REMOVE;
        if (!shared->alive) {
            gst_sample_unref(sample);
            return G_SOURCE_REMOVE;
        }
        GstVideoInfo info;
        GstBuffer* buffer = gst_sample_get_buffer(sample);
        if (!buffer || !gst_video_info_from_caps(&info, gst_sample_get_caps(sample))) {
            gst_sample_unref(sample);
            return G_SOURCE_REMOVE;
        }
        track(shared, buffer, gst_sample_get_segment(sample), &info);
        auto* mapped = new MappedFrame {{}, sample};
        if (!gst_video_frame_map(&mapped->frame, &info, buffer, GST_MAP_READ)) {
            gst_sample_unref(sample);
            delete mapped;
            return G_SOURCE_REMOVE;
        }
        const int width = GST_VIDEO_FRAME_WIDTH(&mapped->frame), height = GST_VIDEO_FRAME_HEIGHT(&mapped->frame);
        const gsize stride = static_cast<gsize>(GST_VIDEO_FRAME_PLANE_STRIDE(&mapped->frame, 0));
        GBytes* bytes = g_bytes_new_with_free_func(GST_VIDEO_FRAME_PLANE_DATA(&mapped->frame, 0), stride * height,
                                                   freeMappedFrame, mapped);
        GdkTexture* texture = gdk_memory_texture_new(width, height, GDK_MEMORY_R8G8B8A8, bytes, stride);
        g_bytes_unref(bytes);
        if (shared->onFrame && *shared->onFrame) (*shared->onFrame)(texture);
        g_object_unref(texture);
        return G_SOURCE_REMOVE;
    }
};

std::string sidecarSubtitle(const std::string& videoPath)
{
    std::filesystem::path path(videoPath);
    for (const char* extension : {".srt", ".ass", ".ssa", ".SRT", ".ASS", ".SSA"}) {
        auto candidate = path;
        candidate.replace_extension(extension);
        std::error_code error;
        if (std::filesystem::is_regular_file(candidate, error)) return candidate.string();
    }
    return {};
}

VideoPlayer::VideoPlayer(bool hardwareDecoding, bool headless) : shared_(std::make_shared<Shared>())
{
    GError* error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error)) {
        std::string message = error ? error->message : "unknown error";
        if (error) g_error_free(error);
        throw std::runtime_error("GStreamer could not initialize: " + message);
    }
    setHardwareDecoding(hardwareDecoding);
    playbin_ = gst_element_factory_make("playbin", "xvista-player");
    if (!playbin_) throw std::runtime_error("GStreamer playbin is not installed (gstreamer1.0-plugins-base).");
    gst_object_ref_sink(playbin_);
    GstElement* sink = nullptr;
    // gtk4paintablesink hands decoded frames (DMABuf, GL or YUV memory) to GTK for GPU conversion and display. The RGBA
    // appsink copy remains for headless use, a missing gstreamer1.0-gtk4, or XVISTA_VIDEO_SINK=appsink.
    const char* forced = std::getenv("XVISTA_VIDEO_SINK");
    if (!headless && !(forced && std::string(forced) == "appsink")) {
        if (GstElement* paintableSink = gst_element_factory_make("gtk4paintablesink", "xvista-video")) {
            g_object_get(paintableSink, "paintable", &paintable_, nullptr);
            if (paintable_) {
                sink = paintableSink;
                g_object_set(sink, "qos", TRUE, nullptr);
                GstPad* pad = gst_element_get_static_pad(sink, "sink");
                gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &Shared::probe, new std::shared_ptr<Shared>(shared_),
                                  [](gpointer data) { delete static_cast<std::shared_ptr<Shared>*>(data); });
                gst_object_unref(pad);
            } else gst_object_unref(gst_object_ref_sink(paintableSink));
        }
    }
    if (!sink) {
        sink = gst_parse_bin_from_description(
            "videoconvertscale n-threads=0 ! video/x-raw,format=RGBA,pixel-aspect-ratio=1/1 ! appsink name=frames", TRUE, &error);
        if (!sink) {
            std::string message = error ? error->message : "unknown error";
            if (error) g_error_free(error);
            gst_object_unref(playbin_);
            throw std::runtime_error("GStreamer video output could not be created: " + message);
        }
        GstElement* appsink = gst_bin_get_by_name(GST_BIN(sink), "frames");
        g_object_set(appsink, "max-buffers", 2u, "enable-last-sample", FALSE, "qos", TRUE, nullptr);
        GstAppSinkCallbacks callbacks {};
        callbacks.new_sample = [](GstAppSink* source, gpointer data) {
            return Shared::deliver(*static_cast<std::shared_ptr<Shared>*>(data), gst_app_sink_pull_sample(source));
        };
        callbacks.new_preroll = [](GstAppSink* source, gpointer data) {
            return Shared::deliver(*static_cast<std::shared_ptr<Shared>*>(data), gst_app_sink_pull_preroll(source));
        };
        gst_app_sink_set_callbacks(GST_APP_SINK(appsink), &callbacks, new std::shared_ptr<Shared>(shared_),
                                   [](gpointer data) { delete static_cast<std::shared_ptr<Shared>*>(data); });
        gst_object_unref(appsink);
    }
    g_object_set(playbin_, "video-sink", sink, "subtitle-font-desc", "Sans 22", nullptr);
    if (headless) {
        GstElement* audio = gst_element_factory_make("fakesink", nullptr);
        g_object_set(audio, "sync", TRUE, nullptr);
        g_object_set(playbin_, "audio-sink", audio, nullptr);
    }
    shared_->onFrame = &onFrame;
    GstBus* bus = gst_element_get_bus(playbin_);
    busWatch_ = gst_bus_add_watch(bus, reinterpret_cast<GstBusFunc>(&VideoPlayer::busCallback), this);
    gst_object_unref(bus);
}

VideoPlayer::~VideoPlayer()
{
    shared_->alive = false;
    if (busWatch_) g_source_remove(busWatch_);
    gst_element_set_state(playbin_, GST_STATE_NULL);
    shared_->clear();
    {
        std::lock_guard<std::mutex> guard(shared_->lock);
        shared_->onFrame = nullptr;
    }
    gst_object_unref(playbin_);
    if (paintable_) g_object_unref(paintable_);
}

int VideoPlayer::busCallback(GstBus*, GstMessage* message, void* self)
{
    static_cast<VideoPlayer*>(self)->handle(message);
    return G_SOURCE_CONTINUE;
}

void VideoPlayer::handle(GstMessage* message)
{
    if (stopped_) return;
    switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_EOS:
        state_.ended = true;
        break;
    case GST_MESSAGE_ERROR: {
        GError* error = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(message, &error, &debug);
        std::string text = "Cannot play " + state_.path + ": " + (error && error->message ? error->message : "unknown error");
        if (error) g_error_free(error);
        g_free(debug);
        if (onError) onError(text);
        break;
    }
    case GST_MESSAGE_TAG: {
        GstTagList* tags = nullptr;
        gst_message_parse_tag(message, &tags);
        if (tags && gst_tag_list_get_scope(tags) == GST_TAG_SCOPE_GLOBAL) {
            std::vector<MediaDetail> rows;
            appendTags(rows, tags, "");
            for (auto& row : rows) {
                auto same = std::find_if(containerTags_.begin(), containerTags_.end(),
                                         [&](const MediaDetail& item) { return item.name == row.name; });
                if (same == containerTags_.end()) containerTags_.push_back(row);
                else same->value = row.value;
            }
        }
        if (tags) gst_tag_list_unref(tags);
        break;
    }
    case GST_MESSAGE_ASYNC_DONE:
        if (GST_MESSAGE_SRC(message) != GST_OBJECT(playbin_)) break;
        if (!startDone_) {
            if (startSeekPending_) {
                startSeekPending_ = false;
                gst_element_seek_simple(playbin_, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                        static_cast<gint64>(startPosition_ * GST_SECOND));
                break;
            }
            startDone_ = true;
            state_.loaded = true;
            readStreamInfo();
            if (!state_.paused) gst_element_set_state(playbin_, GST_STATE_PLAYING);
        } else {
            if (state_.description.empty() || state_.description.rfind(" | ", 0) == 0) readStreamInfo();
            if (pendingSteps_ > 0 && state_.paused) {
                --pendingSteps_;
                sendStep();
            }
        }
        break;
    default:
        break;
    }
}

void VideoPlayer::readStreamInfo()
{
    gint videoCount = 0, audioCount = 0, currentVideo = 0, currentAudio = 0;
    g_object_get(playbin_, "n-video", &videoCount, "n-audio", &audioCount, "current-video", &currentVideo, "current-audio",
                 &currentAudio, nullptr);
    if (videoCount > 0) {
        GstTagList* tags = nullptr;
        GstPad* pad = nullptr;
        g_signal_emit_by_name(playbin_, "get-video-tags", std::max(0, currentVideo), &tags);
        g_signal_emit_by_name(playbin_, "get-video-pad", std::max(0, currentVideo), &pad);
        gchar* codec = nullptr;
        if (tags) gst_tag_list_get_string(tags, GST_TAG_VIDEO_CODEC, &codec);
        GstCaps* caps = pad ? gst_pad_get_current_caps(pad) : nullptr;
        GstVideoInfo info;
        if (caps && gst_video_info_from_caps(&info, caps)) {
            std::string fps = GST_VIDEO_INFO_FPS_N(&info) > 0
                                  ? formatNumber(static_cast<double>(GST_VIDEO_INFO_FPS_N(&info)) / GST_VIDEO_INFO_FPS_D(&info))
                                  : "variable";
            state_.description = std::string(codec ? codec : "") + " | " + std::to_string(GST_VIDEO_INFO_WIDTH(&info)) + " x " +
                                 std::to_string(GST_VIDEO_INFO_HEIGHT(&info)) + " | " + fps + " fps";
            state_.color = primariesName(info.colorimetry.primaries) + " / " + transferName(info.colorimetry.transfer) + " / " +
                           lower(gst_video_format_to_string(GST_VIDEO_INFO_FORMAT(&info)));
        }
        g_free(codec);
        if (caps) gst_caps_unref(caps);
        if (pad) gst_object_unref(pad);
        if (tags) gst_tag_list_unref(tags);
    } else {
        state_.description = "No video stream";
        state_.color = "none";
    }
    if (audioCount > 0) {
        GstTagList* tags = nullptr;
        GstPad* pad = nullptr;
        g_signal_emit_by_name(playbin_, "get-audio-tags", std::max(0, currentAudio), &tags);
        g_signal_emit_by_name(playbin_, "get-audio-pad", std::max(0, currentAudio), &pad);
        gchar* codec = nullptr;
        if (tags) gst_tag_list_get_string(tags, GST_TAG_AUDIO_CODEC, &codec);
        GstCaps* caps = pad ? gst_pad_get_current_caps(pad) : nullptr;
        gint rate = 0, channels = 0;
        if (caps && gst_caps_get_size(caps) > 0) {
            const GstStructure* structure = gst_caps_get_structure(caps, 0);
            gst_structure_get_int(structure, "rate", &rate);
            gst_structure_get_int(structure, "channels", &channels);
        }
        state_.audio = std::string(codec ? codec : "") + " | " + std::to_string(rate) + " Hz | " + std::to_string(channels) +
                       " channels";
        g_free(codec);
        if (caps) gst_caps_unref(caps);
        if (pad) gst_object_unref(pad);
        if (tags) gst_tag_list_unref(tags);
    } else state_.audio = "No audio";

    state_.decoder.clear();
    state_.hardware = false;
    GstIterator* iterator = gst_bin_iterate_recurse(GST_BIN(playbin_));
    GValue item = G_VALUE_INIT;
    while (gst_iterator_next(iterator, &item) == GST_ITERATOR_OK) {
        auto* element = GST_ELEMENT(g_value_get_object(&item));
        GstElementFactory* factory = gst_element_get_factory(element);
        const gchar* klass = factory ? gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS) : nullptr;
        if (klass && std::string(klass).find("Decoder/Video") != std::string::npos) {
            state_.decoder = GST_OBJECT_NAME(factory);
            state_.hardware = std::string(klass).find("Hardware") != std::string::npos;
        }
        g_value_reset(&item);
    }
    g_value_unset(&item);
    gst_iterator_free(iterator);
}

VideoState VideoPlayer::state() const
{
    VideoState result = state_;
    if (!startDone_) return result;
    gint64 value = 0;
    if (gst_element_query_duration(playbin_, GST_FORMAT_TIME, &value) && value > 0)
        result.duration = static_cast<double>(value) / GST_SECOND;
    double last = -1;
    {
        std::lock_guard<std::mutex> guard(shared_->lock);
        last = shared_->lastPts;
    }
    if (state_.paused && last >= 0) result.position = last;
    else if (gst_element_query_position(playbin_, GST_FORMAT_TIME, &value) && value >= 0)
        result.position = static_cast<double>(value) / GST_SECOND;
    if (result.duration > 0) result.position = std::clamp(result.position, 0.0, result.duration);
    return result;
}

void VideoPlayer::startPipeline(double position, bool paused)
{
    const std::string path = state_.path;
    gst_element_set_state(playbin_, GST_STATE_NULL);
    GstBus* bus = gst_element_get_bus(playbin_);
    gst_bus_set_flushing(bus, TRUE);
    gst_bus_set_flushing(bus, FALSE);
    gst_object_unref(bus);
    shared_->clear();
    state_ = {};
    state_.path = path;
    state_.paused = paused;
    containerTags_.clear();
    startPosition_ = position;
    startSeekPending_ = position > 0 && std::isfinite(position);
    startDone_ = false;
    pendingSteps_ = 0;
    stopped_ = false;
    gchar* uri = gst_filename_to_uri(path.c_str(), nullptr);
    gchar* subtitle = subtitlePath_.empty() ? nullptr : gst_filename_to_uri(subtitlePath_.c_str(), nullptr);
    g_object_set(playbin_, "uri", uri, "suburi", subtitle, nullptr);
    g_free(uri);
    g_free(subtitle);
    gst_element_set_state(playbin_, GST_STATE_PAUSED);
}

void VideoPlayer::open(const std::string& path, bool paused, double position)
{
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    state_.path = (error ? std::filesystem::path(path) : absolute).lexically_normal().string();
    subtitlePath_ = sidecarSubtitle(state_.path);
    startPipeline(position, paused);
}

void VideoPlayer::stop()
{
    gst_element_set_state(playbin_, GST_STATE_NULL);
    shared_->clear();
    state_ = {};
    subtitlePath_.clear();
    containerTags_.clear();
    startDone_ = false;
    stopped_ = true;
}

void VideoPlayer::pause()
{
    if (stopped_) return;
    if (state_.paused) play();
    else {
        state_.paused = true;
        if (startDone_) gst_element_set_state(playbin_, GST_STATE_PAUSED);
    }
}

void VideoPlayer::play()
{
    if (stopped_) return;
    state_.paused = false;
    pendingSteps_ = 0;
    if (startDone_) gst_element_set_state(playbin_, GST_STATE_PLAYING);
}

void VideoPlayer::seek(double seconds, bool absolute)
{
    if (!startDone_ || !std::isfinite(seconds)) return;
    const auto current = state();
    double target = absolute ? seconds : current.position + seconds;
    if (current.duration > 0) target = std::min(target, current.duration);
    target = std::max(0.0, target);
    state_.ended = false;
    pendingSteps_ = 0;
    gst_element_seek_simple(playbin_, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                            static_cast<gint64>(target * GST_SECOND));
}

void VideoPlayer::setVolume(double volume)
{
    // Cubic like the slider below 100%; 125% is about 1.95x amplitude (+5.8 dB).
    gst_stream_volume_set_volume(GST_STREAM_VOLUME(playbin_), GST_STREAM_VOLUME_FORMAT_CUBIC, std::clamp(volume, 0.0, MaxVolume) / 100);
}

double VideoPlayer::volume() const
{
    return gst_stream_volume_get_volume(GST_STREAM_VOLUME(playbin_), GST_STREAM_VOLUME_FORMAT_CUBIC) * 100;
}

void VideoPlayer::setMuted(bool muted)
{
    gst_stream_volume_set_mute(GST_STREAM_VOLUME(playbin_), muted);
}

void VideoPlayer::sendStep()
{
    gst_element_send_event(playbin_, gst_event_new_step(GST_FORMAT_BUFFERS, 1, 1.0, TRUE, FALSE));
}

void VideoPlayer::frameStep(bool backwards)
{
    if (!startDone_) return;
    const bool wasPlaying = !state_.paused;
    if (wasPlaying) {
        state_.paused = true;
        gst_element_set_state(playbin_, GST_STATE_PAUSED);
    }
    if (backwards) {
        double last = -1, duration = 0;
        {
            std::lock_guard<std::mutex> guard(shared_->lock);
            last = shared_->lastPts;
            duration = shared_->frameDuration;
        }
        if (duration <= 0) duration = 1.0 / 30;
        if (last < 0) last = state().position;
        // Land inside the previous frame's interval; the decoder keeps the frame that overlaps the seek target.
        const double target = std::max(0.0, last - duration * 0.5);
        state_.ended = false;
        pendingSteps_ = 0;
        gst_element_seek_simple(playbin_, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                static_cast<gint64>(target * GST_SECOND));
    } else if (!wasPlaying && !state_.ended) sendStep();
}

void VideoPlayer::setHardwareDecoding(bool enabled)
{
    GList* features = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
    for (GList* item = features; item; item = item->next) {
        auto* factory = GST_ELEMENT_FACTORY(item->data);
        const gchar* klass = gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS);
        if (!klass) continue;
        const std::string text = klass;
        if (text.find("Decoder") == std::string::npos || text.find("Hardware") == std::string::npos) continue;
        auto& ranks = originalRanks();
        const std::string name = GST_OBJECT_NAME(factory);
        if (!ranks.count(name)) ranks[name] = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory));
        guint rank = enabled ? ranks[name] : static_cast<guint>(GST_RANK_NONE);
        // VA decoders output DMABufs that GTK imports without copies; NVDEC frames are downloaded to system memory first.
        const gchar* plugin = gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(factory));
        if (enabled && plugin && std::string(plugin) == "va" && rank >= GST_RANK_PRIMARY) rank = GST_RANK_PRIMARY + 2;
        gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(factory), rank);
    }
    gst_plugin_feature_list_free(features);
}

int VideoPlayer::subtitleCount() const
{
    if (!startDone_) return 0;
    gint count = 0;
    g_object_get(playbin_, "n-text", &count, nullptr);
    return count;
}

std::vector<SubtitleTrack> VideoPlayer::subtitleTracks() const
{
    std::vector<SubtitleTrack> tracks;
    const int count = subtitleCount();
    gint current = -1;
    g_object_get(playbin_, "current-text", &current, nullptr);
    const bool visible = subtitlesVisible();
    for (int i = 0; i < count; ++i) {
        SubtitleTrack track;
        track.id = i;
        GstTagList* tags = nullptr;
        g_signal_emit_by_name(playbin_, "get-text-tags", i, &tags);
        gchar* text = nullptr;
        if (tags && gst_tag_list_get_string(tags, GST_TAG_TITLE, &text)) track.title = text;
        g_free(text);
        text = nullptr;
        if (tags && (gst_tag_list_get_string(tags, GST_TAG_LANGUAGE_NAME, &text) ||
                     gst_tag_list_get_string(tags, GST_TAG_LANGUAGE_CODE, &text)))
            track.language = text;
        g_free(text);
        text = nullptr;
        // Subtitles parsed by subparse (the external file) report a plain-text/ASS codec without a container.
        gchar* container = nullptr;
        const bool contained = tags && gst_tag_list_get_string(tags, GST_TAG_CONTAINER_FORMAT, &container);
        g_free(container);
        if (tags) gst_tag_list_unref(tags);
        track.external = !subtitlePath_.empty() && !contained;
        if (track.external && track.title.empty()) track.title = std::filesystem::path(subtitlePath_).filename().string();
        track.selected = visible && i == current;
        tracks.push_back(track);
    }
    return tracks;
}

bool VideoPlayer::subtitlesVisible() const
{
    gint flags = 0, current = -1;
    g_object_get(playbin_, "flags", &flags, "current-text", &current, nullptr);
    return (flags & FlagText) != 0 && current >= 0;
}

void VideoPlayer::setSubtitlesVisible(bool visible)
{
    gint flags = 0;
    g_object_get(playbin_, "flags", &flags, nullptr);
    flags = visible ? (flags | FlagText) : (flags & ~FlagText);
    g_object_set(playbin_, "flags", flags, nullptr);
}

void VideoPlayer::selectSubtitle(int id)
{
    g_object_set(playbin_, "current-text", id, nullptr);
    setSubtitlesVisible(true);
}

void VideoPlayer::addSubtitle(const std::string& path)
{
    if (stopped_ || state_.path.empty()) return;
    const auto current = state();
    subtitlePath_ = path;
    setSubtitlesVisible(true);
    startPipeline(current.position, current.paused);
}

std::vector<MediaDetail> VideoPlayer::readMetadata() const
{
    std::vector<MediaDetail> rows;
    const auto current = state();
    for (const auto& tag : containerTags_)
        if (tag.name == GST_TAG_CONTAINER_FORMAT) rows.push_back({"file-format", tag.value});
    rows.push_back({"duration", formatNumber(current.duration)});
    for (const auto& tag : containerTags_) rows.push_back({"metadata / " + tag.name, tag.value});
    struct Kind {
        const char* name;
        const char* count;
        const char* tags;
        const char* pad;
    };
    for (const Kind& kind : {Kind {"video", "n-video", "get-video-tags", "get-video-pad"},
                             Kind {"audio", "n-audio", "get-audio-tags", "get-audio-pad"},
                             Kind {"subtitle", "n-text", "get-text-tags", "get-text-pad"}}) {
        gint count = 0;
        g_object_get(playbin_, kind.count, &count, nullptr);
        for (int i = 0; i < count; ++i) {
            const std::string prefix = "track-list / " + std::string(kind.name) + " " + std::to_string(i) + " / ";
            GstTagList* tags = nullptr;
            g_signal_emit_by_name(playbin_, kind.tags, i, &tags);
            appendTags(rows, tags, prefix);
            if (tags) gst_tag_list_unref(tags);
            GstPad* pad = nullptr;
            g_signal_emit_by_name(playbin_, kind.pad, i, &pad);
            if (pad) {
                GstCaps* caps = gst_pad_get_current_caps(pad);
                appendCaps(rows, caps, prefix + "params / ");
                if (caps) gst_caps_unref(caps);
                gst_object_unref(pad);
            }
        }
    }
    if (!current.decoder.empty())
        rows.push_back({"decoder", current.decoder + (current.hardware ? " (hardware)" : " (software)")});
    return rows;
}
} // namespace xvista
