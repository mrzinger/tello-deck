#include "video_analysis.h"
#include <gst/video/video.h>
#include <string.h>
#include <sys/resource.h>
#ifdef HAVE_NCNN
#include "distance_analyzer.h"
#endif

// A result describes the frame it came from. Past this age the drone may have
// moved too far for it to be true.
static const gint64 MAX_LABEL_AGE_US = 1500 * 1000;

std::vector<std::unique_ptr<VideoAnalyzer>> create_analyzers()
{
    std::vector<std::unique_ptr<VideoAnalyzer>> analyzers;
#ifdef HAVE_NCNN
    analyzers.emplace_back(new DistanceAnalyzer());
#endif
    return analyzers;
}

std::string models_directory()
{
    char *path = g_build_filename(g_get_user_data_dir(), "tello-deck", "models", NULL);
    const std::string directory = path;
    g_free(path);
    return directory;
}

std::string find_model(const char *filename)
{
    std::vector<std::string> directories = {models_directory()};
    char *binary = g_file_read_link("/proc/self/exe", NULL);
    if (binary != NULL) {
        char *directory = g_path_get_dirname(binary);
        directories.push_back(std::string(directory) + "/../share/tello-deck/models");
        directories.push_back(std::string(directory) + "/data/models");
        g_free(directory);
        g_free(binary);
    }
    for (const std::string &directory : directories) {
        const std::string path = directory + "/" + filename;
        if (g_file_test(path.c_str(), G_FILE_TEST_IS_REGULAR)) return path;
    }
    return "";
}

bool scale_to_rgb(GstBuffer *buffer, GstCaps *caps, int width, int height, AnalysisFrame &frame)
{
    GstVideoInfo in_info, out_info;
    if (width <= 0 || height <= 0 || !gst_video_info_from_caps(&in_info, caps)) return false;
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_RGB, width, height);
    // The converter refuses a different frame rate.
    out_info.fps_n = in_info.fps_n;
    out_info.fps_d = in_info.fps_d;

    GstVideoFrame in, out;
    if (!gst_video_frame_map(&in, &in_info, buffer, GST_MAP_READ)) return false;
    GstBuffer *out_buffer = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&out_info), NULL);
    bool ok = out_buffer != NULL && gst_video_frame_map(&out, &out_info, out_buffer, GST_MAP_WRITE);
    if (ok) {
        GstVideoConverter *converter = gst_video_converter_new(&in_info, &out_info,
            gst_structure_new("options", GST_VIDEO_CONVERTER_OPT_RESAMPLER_METHOD,
                              GST_TYPE_VIDEO_RESAMPLER_METHOD, GST_VIDEO_RESAMPLER_METHOD_LINEAR, NULL));
        ok = converter != NULL;
        if (ok) {
            gst_video_converter_frame(converter, &in, &out);
            gst_video_converter_free(converter);
            frame.width = width;
            frame.height = height;
            frame.rgb.resize((size_t)width * height * 3);
            const uint8_t *pixels = static_cast<const uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&out, 0));
            for (int y = 0; y < height; ++y)
                memcpy(&frame.rgb[(size_t)y * width * 3], pixels + y * GST_VIDEO_FRAME_PLANE_STRIDE(&out, 0),
                       width * 3);
        }
        gst_video_frame_unmap(&out);
    }
    if (out_buffer != NULL) gst_buffer_unref(out_buffer);
    gst_video_frame_unmap(&in);
    return ok;
}

VideoAnalysis::VideoAnalysis(std::vector<std::unique_ptr<VideoAnalyzer>> analyzers)
{
    for (auto &analyzer : analyzers) {
        slots.emplace_back(new Slot());
        slots.back()->analyzer = std::move(analyzer);
    }
}

VideoAnalysis::~VideoAnalysis()
{
    {
        std::lock_guard<std::mutex> lock(mutex);
        quit = true;
        wants_frame = false;
    }
    wake.notify_one();
    if (thread.joinable()) thread.join();
    if (next_buffer != nullptr) gst_buffer_unref(next_buffer);
    if (next_caps != nullptr) gst_caps_unref(next_caps);
}

void VideoAnalysis::configure(GKeyFile *settings)
{
    for (auto &slot : slots) slot->analyzer->configure(settings);
}

void VideoAnalysis::set_enabled(size_t index, bool enabled)
{
    {
        std::lock_guard<std::mutex> lock(mutex);
        Slot &slot = *slots[index];
        if (slot.enabled == enabled) return;
        slot.enabled = enabled;
        slot.started = false;
        slot.error.clear();
        slot.labels.clear();
        changed = true;
    }
    // Nothing runs, and no thread exists, until an analyzer is first enabled.
    if (!thread.joinable()) thread = std::thread(&VideoAnalysis::run, this);
    wake.notify_one();
}

std::string VideoAnalysis::status(size_t index)
{
    std::lock_guard<std::mutex> lock(mutex);
    const Slot &slot = *slots[index];
    if (!slot.enabled) return "Off";
    if (!slot.error.empty()) return slot.error;
    return slot.started ? "On" : "Starting";
}

std::vector<AnalysisLabel> VideoAnalysis::labels()
{
    std::lock_guard<std::mutex> lock(mutex);
    const gint64 oldest = g_get_monotonic_time() - MAX_LABEL_AGE_US;
    std::vector<AnalysisLabel> all;
    for (const auto &slot : slots)
        if (slot->enabled && slot->labels_time >= oldest)
            all.insert(all.end(), slot->labels.begin(), slot->labels.end());
    return all;
}

void VideoAnalysis::push_frame(GstBuffer *buffer, GstCaps *caps)
{
    if (!wants_frame || buffer == NULL || caps == NULL) return;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!wants_frame) return;
        wants_frame = false;
        next_buffer = gst_buffer_ref(buffer);
        next_caps = gst_caps_ref(caps);
        next_time = g_get_monotonic_time();
    }
    wake.notify_one();
}

// Starts and stops analyzers to match their switches.
void VideoAnalysis::apply_switches()
{
    for (auto &slot : slots) {
        const bool enabled = slot->enabled;
        if (slot->running && !enabled) {
            slot->analyzer->stop();
            slot->running = false;
        } else if (!slot->running && enabled) {
            std::string error;
            slot->running = slot->analyzer->start(error);
            if (!slot->running) slot->analyzer->stop();
            std::lock_guard<std::mutex> lock(mutex);
            // Off and on again during start() leaves the analyzer running as asked.
            if (slot->running) slot->started = true;
            else slot->error = error.empty() ? "Failed" : error;
        } else if (slot->running) {
            std::lock_guard<std::mutex> lock(mutex);
            slot->started = true;
        }
    }
}

void VideoAnalysis::run()
{
    // On Linux this changes only the calling thread, and the threads it starts.
    setpriority(PRIO_PROCESS, 0, 10);

    std::unique_lock<std::mutex> lock(mutex);
    while (!quit) {
        if (changed) {
            changed = false;
            lock.unlock();
            apply_switches();
            lock.lock();
            continue;
        }
        bool any = false;
        for (const auto &slot : slots) any = any || slot->running;
        wants_frame = any && next_buffer == nullptr;
        wake.wait(lock, [this] { return quit || changed || next_buffer != nullptr; });
        if (quit || changed) continue;

        GstBuffer *buffer = next_buffer;
        GstCaps *caps = next_caps;
        const gint64 time = next_time;
        next_buffer = nullptr;
        next_caps = nullptr;
        lock.unlock();

        GstVideoInfo info;
        const bool valid = gst_video_info_from_caps(&info, caps) && GST_VIDEO_INFO_HEIGHT(&info) > 0;
        for (auto &slot : slots) {
            if (!valid || !slot->running || !slot->enabled) continue;
            int width = 0, height = 0;
            slot->analyzer->frame_size((double)GST_VIDEO_INFO_WIDTH(&info) / GST_VIDEO_INFO_HEIGHT(&info),
                                       width, height);
            AnalysisFrame frame;
            if (!scale_to_rgb(buffer, caps, width, height, frame)) continue;
            std::vector<AnalysisLabel> labels = slot->analyzer->analyze(frame);
            std::lock_guard<std::mutex> guard(mutex);
            slot->labels = std::move(labels);
            slot->labels_time = time;
        }
        gst_buffer_unref(buffer);
        gst_caps_unref(caps);
        lock.lock();
    }
    lock.unlock();
    for (auto &slot : slots)
        if (slot->running) slot->analyzer->stop();
}
