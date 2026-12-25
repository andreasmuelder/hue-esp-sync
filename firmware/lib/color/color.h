#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace color {

using Rgb = std::array<float, 3>;

struct Point {
    float x, z;  // picture edge: x -1 left .. 1 right, z -1 bottom .. 1 top
};

struct Eased {
    Rgb first{}, second{};
};

std::vector<Point> ledPositions(int count, int offset, bool reverse);
std::vector<float> lampWeights(Point lamp, const std::vector<Point>& leds);
Rgb mix(const std::vector<float>& weights, const uint8_t* rgb);
Rgb boost(const Rgb& rgb, float saturation, float brightness);
Rgb toXyBrightness(const Rgb& rgb);
void ease(Eased& state, const Rgb& goal, float smoothing);

}  // namespace color
