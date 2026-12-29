#ifndef VIDEO_ANALYSIS_H
#define VIDEO_ANALYSIS_H

#include <gst/gst.h>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// One video frame, scaled to the size the analyzer asked for. Tightly packed RGB.
struct AnalysisFrame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgb;
};

// Text drawn over the video. Positions are fractions of the frame, from the top left.
struct AnalysisLabel {
    float x = 0.5f;
    float y = 0.5f;
    std::string text;
};

// One video analysis feature. To add a feature, subclass this and list it in
// create_analyzers(). The menu, the settings file, the overlay and the threading
// need no changes.
//
// Every method except id(), name() and configure() runs on the analysis thread.
class VideoAnalyzer {
public:
    virtual ~VideoAnalyzer() {}
    virtual const char *id() const = 0;   // key in the settings file, never change it
    virtual const char *name() const = 0; // label in the menu
    // Reads the analyzer's own settings, if it has any. Runs on the GTK thread, so
    // it must not touch anything the analysis thread uses without protection.
    virtual void configure(GKeyFile *settings) {}
    // Loads models and other large resources. On failure, sets error to a short
    // text for the menu and returns false.
    virtual bool start(std::string &error) = 0;
    // Releases what start() loaded, and forgets anything learned from old frames.
    virtual void stop() = 0;
    // The size frames are scaled to, for video with this aspect ratio.
    virtual void frame_size(double aspect, int &width, int &height) const = 0;
    virtual std::vector<AnalysisLabel> analyze(const AnalysisFrame &frame) = 0;
};

std::vector<std::unique_ptr<VideoAnalyzer>> create_analyzers();

// Where users put model files, and the path of one of them there or in the
// installed app. The path is empty when the file is in neither place.
std::string models_directory();
std::string find_model(const char *filename);

// Scales a decoded video sample to packed RGB. Returns false on failure.
bool scale_to_rgb(GstBuffer *buffer, GstCaps *caps, int width, int height, AnalysisFrame &frame);

// Runs the enabled analyzers one after the other on a low-priority thread. The
// thread takes the newest frame when it is ready for one and skips the rest, so a
// slow analyzer never delays the video or the controls.
class VideoAnalysis {
public:
    explicit VideoAnalysis(std::vector<std::unique_ptr<VideoAnalyzer>> analyzers = create_analyzers());
    ~VideoAnalysis();
    VideoAnalysis(const VideoAnalysis&) = delete;
    VideoAnalysis& operator=(const VideoAnalysis&) = delete;

    size_t count() const { return slots.size(); }
    const char *id(size_t index) const { return slots[index]->analyzer->id(); }
    const char *name(size_t index) const { return slots[index]->analyzer->name(); }
    bool enabled(size_t index) const { return slots[index]->enabled; }
    void configure(GKeyFile *settings);
    void set_enabled(size_t index, bool enabled);
    // "Off", "Starting", "On", or why the analyzer could not start.
    std::string status(size_t index);
    // Labels of the enabled analyzers, without those too old to trust.
    std::vector<AnalysisLabel> labels();

    // Called on the video thread. Only takes a reference to the frame.
    void push_frame(GstBuffer *buffer, GstCaps *caps);

private:
    struct Slot {
        std::unique_ptr<VideoAnalyzer> analyzer;
        std::atomic<bool> enabled{false};
        bool running = false; // analysis thread only
        // Guarded by mutex.
        std::string error;
        bool started = false;
        std::vector<AnalysisLabel> labels;
        gint64 labels_time = 0;
    };

    std::vector<std::unique_ptr<Slot>> slots;
    std::mutex mutex;
    std::condition_variable wake;
    std::atomic<bool> wants_frame{false};
    bool quit = false;
    bool changed = false;
    GstBuffer *next_buffer = nullptr;
    GstCaps *next_caps = nullptr;
    gint64 next_time = 0;
    std::thread thread;

    void run();
    void apply_switches();
};

#endif // VIDEO_ANALYSIS_H
