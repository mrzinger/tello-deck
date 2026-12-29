#ifndef DISTANCE_ANALYZER_H
#define DISTANCE_ANALYZER_H

#include "distance_estimate.h"
#include "video_analysis.h"
#include <memory>

namespace ncnn { class Net; }

// Estimates the distance to the object under the crosshair from single frames,
// with a neural network that was trained to predict depth in metres.
class DistanceAnalyzer : public VideoAnalyzer {
public:
    DistanceAnalyzer();
    ~DistanceAnalyzer();

    const char *id() const override { return "distance"; }
    const char *name() const override { return "Distance"; }
    void configure(GKeyFile *settings) override;
    bool start(std::string &error) override;
    void stop() override;
    void frame_size(double aspect, int &width, int &height) const override;
    std::vector<AnalysisLabel> analyze(const AnalysisFrame &frame) override;

    // Unfiltered distance for one frame, or a negative value. For the test command.
    float measure(const AnalysisFrame &frame);
    // Set before start() to keep the work off the graphics chip.
    bool use_gpu = true;
    // Where the network runs, once started.
    std::string device() const { return device_name; }

private:
    std::unique_ptr<ncnn::Net> net;
    bool gpu_instance;
    std::string device_name;
    std::atomic<float> scale; // measured correction, 1 when not calibrated
    DistanceFilter filter;
};

#endif // DISTANCE_ANALYZER_H
