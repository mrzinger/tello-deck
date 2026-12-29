#include "distance_estimate.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>

static const float NEAREST = 0.4f;
static const float FARTHEST = 10.0f;
// Radius of the measured area, as a fraction of the depth map's height.
static const float RADIUS = 0.05f;
// Largest difference across the measured area, relative to its middle value.
static const float MAX_SPREAD = 0.3f;
static const size_t FILTER_SIZE = 3;

float distance_at_center(const float *depth, int width, int height, int stride)
{
    const int radius = std::max(1, (int)lrintf(height * RADIUS));
    if (width < 2 * radius + 1 || height < 2 * radius + 1) return -1;
    std::vector<float> values;
    for (int y = height / 2 - radius; y <= height / 2 + radius; ++y) {
        for (int x = width / 2 - radius; x <= width / 2 + radius; ++x) {
            const float value = depth[y * stride + x];
            if (!std::isfinite(value) || value <= 0) return -1;
            values.push_back(value);
        }
    }
    std::sort(values.begin(), values.end());
    const float middle = values[values.size() / 2];
    const float spread = values[values.size() * 9 / 10] - values[values.size() / 10];
    return spread > MAX_SPREAD * middle ? -1 : middle;
}

float DistanceFilter::add(float metres)
{
    if (metres < 0) {
        recent.clear();
        return -1;
    }
    recent.push_back(metres);
    if (recent.size() > FILTER_SIZE) recent.erase(recent.begin());
    if (recent.size() < FILTER_SIZE) return -1;
    std::vector<float> sorted = recent;
    std::sort(sorted.begin(), sorted.end());
    return sorted[sorted.size() / 2];
}

std::string distance_text(float metres)
{
    if (!(metres >= NEAREST && metres <= FARTHEST)) return "";
    char text[32];
    if (metres < 4.75f) snprintf(text, sizeof(text), "≈ %.1f m", roundf(metres * 2) / 2);
    else snprintf(text, sizeof(text), "≈ %.0f m", roundf(metres));
    return text;
}
