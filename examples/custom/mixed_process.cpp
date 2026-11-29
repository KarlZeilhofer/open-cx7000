// Mixed numeric PDO example: the generated project normally supplies these
// typed pins and exact offsets in cx7000_io.hpp. This model is tested in QEMU.
#include <cx7000/arduino.hpp>

namespace pins
{
constexpr cx7000::IoChannel<bool, false> enable{0, 0, 0};
constexpr cx7000::IoChannel<std::uint8_t, false> small{1, 0, 1, 3};
constexpr cx7000::IoChannel<std::int8_t, false> signed_small{2, 0, 4, 4};
constexpr cx7000::IoChannel<std::int16_t, false> signed_word{3, 0, 16};
constexpr cx7000::IoChannel<std::uint32_t, false> counter{4, 0, 32};
constexpr cx7000::IoChannel<std::int64_t, false> wide{5, 0, 64};
constexpr cx7000::IoChannel<float, false> voltage{6, 0, 128};
constexpr cx7000::IoChannel<double, false> precise{7, 0, 192};
constexpr cx7000::IoChannel<std::uint16_t, false> crossing{8, 0, 501, 11};
constexpr cx7000::IoChannel<bool, true> output{0, 0, 0};
constexpr cx7000::IoChannel<std::uint8_t, true> small_out{1, 0, 1, 3};
constexpr cx7000::IoChannel<std::int8_t, true> signed_small_out{2, 0, 4, 4};
constexpr cx7000::IoChannel<std::int16_t, true> signed_word_out{3, 0, 16};
constexpr cx7000::IoChannel<std::uint32_t, true> counter_out{4, 0, 32};
constexpr cx7000::IoChannel<std::int64_t, true> wide_out{5, 0, 64};
constexpr cx7000::IoChannel<float, true> voltage_out{6, 0, 128};
constexpr cx7000::IoChannel<double, true> precise_out{7, 0, 192};
constexpr cx7000::IoChannel<std::uint16_t, true> crossing_out{8, 0, 501, 11};
} // namespace pins
std::uint32_t iterations;
float gain = 2.5F;
const std::uint16_t device_version = 7;
bool trigger_bad_pin;
CX_EXPORT(iterations);
CX_EXPORT(gain);
CX_EXPORT_READONLY(device_version);
CX_EXPORT(trigger_bad_pin);
void setup()
{
    logMessage("mixed setup");
}
void loop()
{
    ++iterations;
    digitalWrite(pins::output, digitalRead(pins::enable));
    analogWrite(pins::small_out, analogRead(pins::small));
    analogWrite(pins::signed_small_out, analogRead(pins::signed_small));
    analogWrite(pins::signed_word_out, analogRead(pins::signed_word));
    analogWrite(pins::counter_out, analogRead(pins::counter) + iterations);
    analogWrite(pins::wide_out, analogRead(pins::wide));
    analogWrite(pins::voltage_out, analogRead(pins::voltage) * gain);
    analogWrite(pins::precise_out, analogRead(pins::precise));
    analogWrite(pins::crossing_out, analogRead(pins::crossing));
    logValue("iterations", iterations);
    if (trigger_bad_pin)
        analogWrite(cx7000::IoChannel<std::uint32_t, true>{9, 0, 511}, 1U);
}
