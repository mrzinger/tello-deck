#include "distance_estimate.h"
#include "video_analysis.h"
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(EXIT_FAILURE); \
        } \
    } while (0)

static void test_distance_at_center()
{
    const int width = 80, height = 60;
    std::vector<float> depth(width * height, 6);
    for (int y = 20; y < 40; ++y)
        for (int x = 30; x < 50; ++x) depth[y * width + x] = 2;
    CHECK(distance_at_center(depth.data(), width, height, width) == 2);

    // Half object, half background: there is no single distance.
    for (int y = 0; y < height; ++y)
        for (int x = 40; x < width; ++x) depth[y * width + x] = 6;
    CHECK(distance_at_center(depth.data(), width, height, width) < 0);

    depth.assign(width * height, 3);
    depth[height / 2 * width + width / 2] = NAN;
    CHECK(distance_at_center(depth.data(), width, height, width) < 0);
}

static void test_filter()
{
    DistanceFilter filter;
    CHECK(filter.add(2) < 0);
    CHECK(filter.add(2) < 0);
    CHECK(filter.add(2) == 2);
    CHECK(filter.add(9) == 2); // one bad frame does not show
    CHECK(filter.add(9) == 9);
    CHECK(filter.add(-1) < 0);
    CHECK(filter.add(3) < 0);
}

static void test_text()
{
    CHECK(distance_text(2.6f) == "≈ 2.5 m");
    CHECK(distance_text(6.4f) == "≈ 6 m");
    CHECK(distance_text(0.1f).empty());
    CHECK(distance_text(15).empty());
    CHECK(distance_text(-1).empty());
    CHECK(distance_text(NAN).empty());
}

struct FakeState {
    std::atomic<int> starts{0}, stops{0}, frames{0};
    std::atomic<bool> fail{false};
    std::atomic<int> red{-1};
};

class FakeAnalyzer : public VideoAnalyzer {
public:
    explicit FakeAnalyzer(FakeState &state) : state(state) {}
    const char *id() const override { return "fake"; }
    const char *name() const override { return "Fake"; }
    bool start(std::string &error) override
    {
        ++state.starts;
        if (state.fail) error = "Broken";
        return !state.fail;
    }
    void stop() override { ++state.stops; }
    void frame_size(double aspect, int &width, int &height) const override
    {
        height = 6;
        width = (int)lrint(6 * aspect);
    }
    std::vector<AnalysisLabel> analyze(const AnalysisFrame &frame) override
    {
        CHECK(frame.width == 8 && frame.height == 6 && frame.rgb.size() == 8 * 6 * 3);
        state.red = frame.rgb[0];
        usleep(50000);
        ++state.frames;
        AnalysisLabel label;
        label.text = "seen";
        return {label};
    }

private:
    FakeState &state;
};

template <typename Condition> static void wait_for(Condition condition)
{
    for (int i = 0; i < 500 && !condition(); ++i) usleep(10000);
    CHECK(condition());
}

static void test_switching()
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_BGRx, 960, 720);
    info.fps_n = 30;
    info.fps_d = 1;
    GstCaps *caps = gst_video_info_to_caps(&info);
    GstBuffer *buffer = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstMapInfo map;
    CHECK(gst_buffer_map(buffer, &map, GST_MAP_WRITE));
    for (gsize i = 0; i < map.size; i += 4) {
        map.data[i] = map.data[i + 1] = map.data[i + 3] = 0;
        map.data[i + 2] = 200;
    }
    gst_buffer_unmap(buffer, &map);

    FakeState state;
    {
        std::vector<std::unique_ptr<VideoAnalyzer>> analyzers;
        analyzers.emplace_back(new FakeAnalyzer(state));
        VideoAnalysis analysis(std::move(analyzers));

        // Disabled: nothing loads and frames are ignored.
        CHECK(analysis.status(0) == "Off");
        analysis.push_frame(buffer, caps);
        usleep(50000);
        CHECK(state.starts == 0 && state.frames == 0);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(buffer) == 1);

        state.fail = true;
        analysis.set_enabled(0, true);
        wait_for([&] { return analysis.status(0) == "Broken"; });
        analysis.set_enabled(0, false);
        CHECK(analysis.status(0) == "Off");

        state.fail = false;
        analysis.set_enabled(0, true);
        wait_for([&] { return analysis.status(0) == "On"; });
        // Frames arrive faster than they can be analyzed. The rest are skipped.
        int pushed = 0;
        const gint64 start = g_get_monotonic_time();
        while (state.frames < 3 && g_get_monotonic_time() - start < 5 * G_USEC_PER_SEC) {
            analysis.push_frame(buffer, caps);
            ++pushed;
            usleep(5000);
        }
        CHECK(state.frames >= 3 && pushed > state.frames);
        CHECK(state.red >= 198 && state.red <= 202);
        CHECK(analysis.labels().size() == 1 && analysis.labels()[0].text == "seen");

        analysis.set_enabled(0, false);
        CHECK(analysis.labels().empty());
        wait_for([&] { return state.stops == 2; });
        analysis.set_enabled(0, true);
        wait_for([&] { return analysis.status(0) == "On"; });
    }
    CHECK(state.starts == 3 && state.stops == 3);
    CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(buffer) == 1);
    gst_buffer_unref(buffer);
    gst_caps_unref(caps);
}

int main(int argc, char *argv[])
{
    gst_init(&argc, &argv);
    test_distance_at_center();
    test_filter();
    test_text();
    test_switching();
    printf("video analysis: ok\n");
    return EXIT_SUCCESS;
}
