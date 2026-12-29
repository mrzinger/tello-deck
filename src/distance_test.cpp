#include "distance_test.h"
#include "distance_analyzer.h"
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

struct Measurement {
    std::string file;
    double seconds = 0;
    double metres = 0;
};

// "FILE=METRES" or "FILE@SECONDS=METRES".
static bool parse_measurement(const char *text, Measurement &measurement)
{
    const std::string value = text;
    const size_t equals = value.rfind('=');
    if (equals == std::string::npos || equals == 0) return false;
    char *end = NULL;
    measurement.metres = g_ascii_strtod(value.c_str() + equals + 1, &end);
    if (*end != '\0' || !(measurement.metres > 0)) return false;
    measurement.file = value.substr(0, equals);
    const size_t at = measurement.file.rfind('@');
    if (at != std::string::npos && at + 1 < measurement.file.size()) {
        const double seconds = g_ascii_strtod(measurement.file.c_str() + at + 1, &end);
        if (*end == '\0' && seconds >= 0) {
            measurement.seconds = seconds;
            measurement.file.resize(at);
        }
    }
    return true;
}

// Decodes one frame of a photo or video.
static GstSample *load_sample(const std::string &file, double seconds)
{
    char *path = g_canonicalize_filename(file.c_str(), NULL);
    char *uri = g_filename_to_uri(path, NULL, NULL);
    g_free(path);
    if (uri == NULL) return NULL;
    GstElement *pipeline = gst_parse_launch(
        "uridecodebin name=source ! videoconvert ! video/x-raw,format=RGB ! fakesink name=sink sync=false", NULL);
    if (pipeline == NULL) {
        g_free(uri);
        return NULL;
    }
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    g_object_set(source, "uri", uri, NULL);
    g_free(uri);

    const GstClockTime timeout = 20 * GST_SECOND;
    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    bool ready = gst_element_get_state(pipeline, NULL, NULL, timeout) == GST_STATE_CHANGE_SUCCESS;
    if (ready && seconds > 0)
        ready = gst_element_seek_simple(pipeline, GST_FORMAT_TIME,
                                        (GstSeekFlags)(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                        (gint64)(seconds * GST_SECOND)) &&
                gst_element_get_state(pipeline, NULL, NULL, timeout) == GST_STATE_CHANGE_SUCCESS;
    GstSample *sample = NULL;
    if (ready) g_object_get(sink, "last-sample", &sample, NULL);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(source);
    gst_object_unref(sink);
    gst_object_unref(pipeline);
    return sample;
}

static bool load_frame(const DistanceAnalyzer &analyzer, const Measurement &measurement, AnalysisFrame &frame)
{
    GstSample *sample = load_sample(measurement.file, measurement.seconds);
    if (sample == NULL) return false;
    GstVideoInfo info;
    bool ok = gst_sample_get_buffer(sample) != NULL && gst_sample_get_caps(sample) != NULL &&
              gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) && info.height > 0;
    if (ok) {
        int width, height;
        analyzer.frame_size((double)info.width / info.height, width, height);
        ok = scale_to_rgb(gst_sample_get_buffer(sample), gst_sample_get_caps(sample), width, height, frame);
    }
    gst_sample_unref(sample);
    return ok;
}

static void print_speed(DistanceAnalyzer &analyzer)
{
    AnalysisFrame frame;
    analyzer.frame_size(4.0 / 3, frame.width, frame.height);
    frame.rgb.assign((size_t)frame.width * frame.height * 3, 128);
    // The first run also prepares the graphics chip, so it is not counted.
    analyzer.measure(frame);
    std::vector<double> times;
    const gint64 start = g_get_monotonic_time();
    while (times.size() < 50 && (times.size() < 5 || g_get_monotonic_time() - start < 10 * G_USEC_PER_SEC)) {
        const gint64 before = g_get_monotonic_time();
        analyzer.measure(frame);
        times.push_back((g_get_monotonic_time() - before) / 1000.0);
    }
    std::sort(times.begin(), times.end());
    const double middle = times[times.size() / 2];
    printf("Runs on %s: %.0f ms per estimate, %.1f estimates per second (slowest %.0f ms)\n",
           analyzer.device().c_str(), middle, 1000 / middle, times.back());
}

static bool save_scale(double scale)
{
    char *path = g_build_filename(g_get_user_config_dir(), "tello-deck", "settings.ini", NULL);
    char *directory = g_path_get_dirname(path);
    GKeyFile *settings = g_key_file_new();
    GError *error = NULL;
    // Only a missing file may be replaced by a new one.
    bool ok = g_key_file_load_from_file(settings, path, G_KEY_FILE_KEEP_COMMENTS, &error) ||
              g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
    g_clear_error(&error);
    g_key_file_set_double(settings, "distance", "scale", scale);
    ok = ok && g_mkdir_with_parents(directory, 0700) == 0 && g_key_file_save_to_file(settings, path, NULL);
    g_key_file_unref(settings);
    g_free(directory);
    g_free(path);
    return ok;
}

int test_distance(int argc, char *argv[])
{
    bool save = false;
    bool gpu = true;
    std::vector<Measurement> measurements;
    for (int i = 0; i < argc; ++i) {
        Measurement measurement;
        if (strcmp(argv[i], "--save") == 0) save = true;
        else if (strcmp(argv[i], "--cpu") == 0) gpu = false;
        else if (parse_measurement(argv[i], measurement)) measurements.push_back(measurement);
        else {
            fprintf(stderr, "Usage: tello --test-distance [--cpu] [--save] [PHOTO=METRES | VIDEO@SECONDS=METRES]...\n"
                            "The measured object must be in the middle of the picture.\n"
                            "--save corrects the app's estimates with these measurements.\n");
            return EXIT_FAILURE;
        }
    }

    gst_init(NULL, NULL);
    // Not configured from the settings, so that a new correction does not build on
    // an old one.
    DistanceAnalyzer analyzer;
    analyzer.use_gpu = gpu;
    std::string error;
    if (!analyzer.start(error)) {
        fprintf(stderr, "Could not start the distance estimate: %s\n", error.c_str());
        return EXIT_FAILURE;
    }
    print_speed(analyzer);
    if (measurements.empty()) return EXIT_SUCCESS;

    std::vector<double> ratios;
    std::vector<std::pair<double, double>> pairs;
    printf("\nMeasured  Estimate  Error  File\n");
    for (const Measurement &measurement : measurements) {
        AnalysisFrame frame;
        std::string name = measurement.file;
        if (measurement.seconds > 0) name += " at " + std::to_string(measurement.seconds).substr(0, 6) + " s";
        if (!load_frame(analyzer, measurement, frame)) {
            printf("%6.2f m   could not be read  %s\n", measurement.metres, name.c_str());
            continue;
        }
        const double estimate = analyzer.measure(frame);
        if (estimate < 0) {
            printf("%6.2f m   no clear distance  %s\n", measurement.metres, name.c_str());
            continue;
        }
        printf("%6.2f m  %6.2f m  %+4.0f%%  %s\n", measurement.metres, estimate,
               (estimate / measurement.metres - 1) * 100, name.c_str());
        ratios.push_back(measurement.metres / estimate);
        pairs.emplace_back(measurement.metres, estimate);
    }
    if (ratios.empty()) return EXIT_FAILURE;

    std::sort(ratios.begin(), ratios.end());
    const size_t half = ratios.size() / 2;
    const double scale = ratios.size() % 2 == 1 ? ratios[half] : (ratios[half - 1] + ratios[half]) / 2;
    double before = 0, after = 0;
    for (const auto &pair : pairs) {
        before += fabs(pair.second - pair.first) / pairs.size();
        after += fabs(pair.second * scale - pair.first) / pairs.size();
    }
    printf("\nAverage error %.2f m. With correction factor %.2f: %.2f m on these same files.\n",
           before, scale, after);
    if (!save) return EXIT_SUCCESS;
    if (ratios.size() < 3) {
        fprintf(stderr, "Not saved: at least 3 usable measurements are needed.\n");
        return EXIT_FAILURE;
    }
    if (scale < 0.1 || scale > 10 || !save_scale(scale)) {
        fprintf(stderr, "The correction factor could not be saved.\n");
        return EXIT_FAILURE;
    }
    printf("Saved. The app uses it from the next launch.\n");
    return EXIT_SUCCESS;
}
