#include "distance_analyzer.h"
#include <math.h>
#include <ncnn/gpu.h>
#include <ncnn/net.h>

// The size and names the network was exported with, see tools/export_depth_model.py.
static const int INPUT_WIDTH = 392;
static const int INPUT_HEIGHT = 294;
static const char *MODEL = "depth-anything-v2-metric-indoor-small";
static const char *INPUT = "in0";
static const char *OUTPUT = "out0";

// The network's output depends on the lens and on the size it is given. This factor
// makes it metres. It is the median over 49 indoor photos from the NYU Depth V2
// dataset, cropped to the Tello's CAMERA_FOCAL_LENGTH at the size above. It grows in
// proportion to the focal length, and must be measured again if either changes.
static const double OUTPUT_TO_METRES = 0.82;

DistanceAnalyzer::DistanceAnalyzer() : gpu_instance(false), scale(1) {}

DistanceAnalyzer::~DistanceAnalyzer()
{
    stop();
}

void DistanceAnalyzer::configure(GKeyFile *settings)
{
    const double value = g_key_file_get_double(settings, "distance", "scale", NULL);
    scale = value >= 0.1 && value <= 10 ? value : 1;
}

bool DistanceAnalyzer::start(std::string &error)
{
    const std::string param = find_model((std::string(MODEL) + ".ncnn.param").c_str());
    const std::string bin = find_model((std::string(MODEL) + ".ncnn.bin").c_str());
    if (param.empty() || bin.empty()) {
        error = "No model file";
        g_warning("Distance needs %s.ncnn.param and .ncnn.bin in %s", MODEL, models_directory().c_str());
        return false;
    }

    int gpu = -1;
    if (use_gpu) {
        gpu_instance = true;
        if (ncnn::create_gpu_instance() == 0) {
            // Type 3 is a processor pretending to be a graphics chip, which is
            // slower than using the processor directly.
            gpu = ncnn::get_default_gpu_index();
            if (gpu >= 0 && ncnn::get_gpu_info(gpu).type() == 3) gpu = -1;
        }
    }

    net.reset(new ncnn::Net());
    net->opt.use_vulkan_compute = gpu >= 0;
    // Leave most of the processor to the video and the controls.
    net->opt.num_threads = 2;
    if (gpu >= 0) net->set_vulkan_device(gpu);
    device_name = gpu >= 0 ? ncnn::get_gpu_info(gpu).device_name() : "processor";
    if (net->load_param(param.c_str()) != 0 || net->load_model(bin.c_str()) != 0) {
        error = "Bad model file";
        return false;
    }
    g_message("Distance runs on: %s", device_name.c_str());
    return true;
}

void DistanceAnalyzer::stop()
{
    filter.reset();
    net.reset();
    if (gpu_instance) ncnn::destroy_gpu_instance();
    gpu_instance = false;
}

void DistanceAnalyzer::frame_size(double aspect, int &width, int &height) const
{
    // measure() uses the middle INPUT_WIDTH columns of wider video.
    height = INPUT_HEIGHT;
    width = MAX(INPUT_WIDTH, (int)lrint(INPUT_HEIGHT * aspect));
}

float DistanceAnalyzer::measure(const AnalysisFrame &frame)
{
    if (!net || frame.width < INPUT_WIDTH || frame.height != INPUT_HEIGHT) return -1;
    ncnn::Mat input = ncnn::Mat::from_pixels_roi(frame.rgb.data(), ncnn::Mat::PIXEL_RGB,
        frame.width, frame.height, (frame.width - INPUT_WIDTH) / 2, 0, INPUT_WIDTH, INPUT_HEIGHT);
    const float mean[] = {0.485f * 255, 0.456f * 255, 0.406f * 255};
    const float norm[] = {1 / (0.229f * 255), 1 / (0.224f * 255), 1 / (0.225f * 255)};
    input.substract_mean_normalize(mean, norm);

    ncnn::Extractor extractor = net->create_extractor();
    ncnn::Mat depth;
    if (extractor.input(INPUT, input) != 0 || extractor.extract(OUTPUT, depth) != 0) return -1;
    if (depth.w != INPUT_WIDTH || depth.h != INPUT_HEIGHT) return -1;
    const ncnn::Mat plane = depth.dims == 3 ? depth.channel(0) : depth;
    const float metres = distance_at_center(plane, plane.w, plane.h, plane.w);
    return metres < 0 ? -1 : metres * scale * OUTPUT_TO_METRES;
}

std::vector<AnalysisLabel> DistanceAnalyzer::analyze(const AnalysisFrame &frame)
{
    AnalysisLabel label;
    label.text = distance_text(filter.add(measure(frame)));
    if (label.text.empty()) return {};
    return {label};
}
