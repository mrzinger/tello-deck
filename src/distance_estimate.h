#ifndef DISTANCE_ESTIMATE_H
#define DISTANCE_ESTIMATE_H

#include <string>
#include <vector>

// Turns depth maps into one steady distance for whatever is under the crosshair.
// Has no dependencies, so that it can be tested without a model.

// Distance in metres at the center of a depth map, or a negative value when the
// center has no single clear distance, such as at the edge of an object.
float distance_at_center(const float *depth, int width, int height, int stride);

// Combines the latest distances, so that one bad frame does not show.
class DistanceFilter {
public:
    void reset() { recent.clear(); }
    // Pass a negative value for a frame without a distance. Returns the distance
    // to show, or a negative value to show nothing.
    float add(float metres);

private:
    std::vector<float> recent;
};

// "≈ 2.5 m". Rounded to what the estimate can support. Empty for a distance
// that is outside the range where the estimate means anything.
std::string distance_text(float metres);

#endif // DISTANCE_ESTIMATE_H
