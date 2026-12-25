#include <unity.h>

#include "color.h"

using namespace color;

void setUp() {}
void tearDown() {}

static void checkXy(Rgb rgb, float x, float y) {
    const Rgb out = toXyBrightness(rgb);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, x, out[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, y, out[1]);
    TEST_ASSERT_EQUAL_FLOAT(1, out[2]);
}

void test_primaries_map_to_their_srgb_chromaticity() {
    checkXy({1, 0, 0}, 0.64f, 0.33f);
    checkXy({0, 1, 0}, 0.30f, 0.60f);
    checkXy({0, 0, 1}, 0.15f, 0.06f);
    checkXy({1, 1, 1}, 0.3127f, 0.3290f);
}

void test_black_has_no_brightness() { TEST_ASSERT_EQUAL_FLOAT(0, toXyBrightness({0, 0, 0})[2]); }

void test_led_ring_runs_clockwise_from_top_left() {
    const auto leds = ledPositions(73, 0, false);
    TEST_ASSERT_EQUAL(73, leds.size());
    TEST_ASSERT_TRUE(leds[0].x < -0.9f && leds[0].z == 1);
    TEST_ASSERT_TRUE(leds[21].x == 1 && leds[21].z > 0.9f);
    TEST_ASSERT_TRUE(leds[72].x == -1 && leds[72].z > 0.9f);
}

void test_offset_and_reverse_wrap_around() {
    const auto plain = ledPositions(73, 0, false);
    const auto turned = ledPositions(73, 5, true);
    TEST_ASSERT_EQUAL_FLOAT(plain[5].x, turned[0].x);
    TEST_ASSERT_EQUAL_FLOAT(plain[72].z, turned[6].z);
    TEST_ASSERT_EQUAL_FLOAT(plain[72].z, ledPositions(73, -1, false)[0].z);
}

void test_lamp_keeps_the_colour_next_to_it() {
    const auto leds = ledPositions(73, 0, false);
    std::vector<uint8_t> rgb;
    for (const auto& led : leds) {
        const bool red = led.x > 0.2f;
        rgb.insert(rgb.end(), {uint8_t(red ? 255 : 0), 0, uint8_t(red ? 0 : 255)});
    }
    const Rgb out = mix(lampWeights({0.75f, -1.3f}, leds), rgb.data());
    TEST_ASSERT_TRUE(out[0] > 0.95f);
    TEST_ASSERT_TRUE(out[2] < 0.25f);
}

void test_boost_limits_without_changing_the_hue() {
    const Rgb out = boost({1, 0.2f, 0.1f}, 1, 1.5f);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 1, out[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.2f, out[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.1f, out[2]);
}

void test_easing_starts_softly_and_arrives() {
    Eased state;
    ease(state, {1, 1, 1}, 0.86f);
    TEST_ASSERT_TRUE(state.second[0] < 0.03f);
    for (int i = 0; i < 100; i++) ease(state, {1, 1, 1}, 0.86f);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 1, state.second[0]);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_primaries_map_to_their_srgb_chromaticity);
    RUN_TEST(test_black_has_no_brightness);
    RUN_TEST(test_led_ring_runs_clockwise_from_top_left);
    RUN_TEST(test_offset_and_reverse_wrap_around);
    RUN_TEST(test_lamp_keeps_the_colour_next_to_it);
    RUN_TEST(test_boost_limits_without_changing_the_hue);
    RUN_TEST(test_easing_starts_softly_and_arrives);
    return UNITY_END();
}
