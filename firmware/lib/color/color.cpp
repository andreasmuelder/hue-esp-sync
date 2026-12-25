#include "color.h"

#include <algorithm>
#include <cmath>

namespace color {

namespace {
constexpr float kReach = 0.25f;
constexpr float kGamma = 2.2f;

const std::array<float, 256>& linearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; i++) t[i] = std::pow(i / 255.0f, kGamma);
        return t;
    }();
    return table;
}

float srgbToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
}  // namespace

std::vector<Point> ledPositions(int count, int offset, bool reverse) {
    if (count <= 0) return {};
    const int top = std::lround(count * 4 / 14.0);
    const int right = (count - 2 * top) / 2;
    const int sides[] = {top, right, top, count - 2 * top - right};
    std::vector<Point> ring;
    ring.reserve(count);
    for (int side = 0; side < 4; side++) {
        for (int i = 0; i < sides[side]; i++) {
            const float t = (i + 0.5f) / sides[side] * 2 - 1;
            const Point edge[] = {{t, 1}, {1, -t}, {-t, -1}, {-1, t}};
            ring.push_back(edge[side]);
        }
    }
    std::vector<Point> result(count);
    for (int i = 0; i < count; i++) {
        const int index = (offset + (reverse ? -i : i)) % count;
        result[i] = ring[index < 0 ? index + count : index];
    }
    return result;
}

std::vector<float> lampWeights(Point lamp, const std::vector<Point>& leds) {
    std::vector<float> weights(leds.size());
    if (leds.empty()) return weights;
    for (size_t i = 0; i < leds.size(); i++) {
        const float dx = lamp.x - leds[i].x, dz = lamp.z - leds[i].z;
        weights[i] = dx * dx + dz * dz;
    }
    const float nearest = *std::min_element(weights.begin(), weights.end());
    float total = 0;
    for (float& w : weights) {
        w = std::exp((nearest - w) / (2 * kReach * kReach));
        total += w;
    }
    for (float& w : weights) w /= total;
    return weights;
}

Rgb mix(const std::vector<float>& weights, const uint8_t* rgb) {
    const auto& linear = linearTable();
    Rgb sum{};
    for (size_t i = 0; i < weights.size(); i++) {
        for (int k = 0; k < 3; k++) sum[k] += weights[i] * linear[rgb[i * 3 + k]];
    }
    for (float& v : sum) v = std::pow(v, 1 / kGamma);
    return sum;
}

Rgb boost(const Rgb& rgb, float saturation, float brightness) {
    const float grey = (rgb[0] + rgb[1] + rgb[2]) / 3;
    Rgb out;
    float peak = 1;
    for (int k = 0; k < 3; k++) {
        out[k] = std::max(0.0f, (grey + (rgb[k] - grey) * saturation) * brightness);
        peak = std::max(peak, out[k]);
    }
    for (float& v : out) v /= peak;
    return out;
}

Rgb toXyBrightness(const Rgb& rgb) {
    const float r = srgbToLinear(rgb[0]), g = srgbToLinear(rgb[1]), b = srgbToLinear(rgb[2]);
    const float x = 0.4124f * r + 0.3576f * g + 0.1805f * b;
    const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    const float z = 0.0193f * r + 0.1192f * g + 0.9505f * b;
    const float total = x + y + z;
    if (total <= 0) return {0.3127f, 0.3290f, 0};
    return {x / total, y / total, std::max({rgb[0], rgb[1], rgb[2]})};
}

void ease(Eased& state, const Rgb& goal, float smoothing) {
    for (int k = 0; k < 3; k++) {
        state.first[k] += (goal[k] - state.first[k]) * (1 - smoothing);
        state.second[k] += (state.first[k] - state.second[k]) * (1 - smoothing);
    }
}

}  // namespace color
