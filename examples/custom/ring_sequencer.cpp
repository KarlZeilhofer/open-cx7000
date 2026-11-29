#include <cx7000/arduino.hpp>
#include "cx7000_io.hpp"

// Example for CX7000 + EL1004 + EL2008 + EL1862 + EL2872. The generated
// mapping assigns EL1862/EL2872 channels 1..16 to input/output slots 12..27.
static_assert(cx7000::io::input_count == 28 && cx7000::io::output_count == 28);

#ifndef CX7000_TABLE_WORDS
#define CX7000_TABLE_WORDS 256
#endif
#ifndef CX7000_HISTORY_WORDS
#define CX7000_HISTORY_WORDS 128
#endif
static_assert(CX7000_TABLE_WORDS >= 256 && CX7000_HISTORY_WORDS >= 128);

std::uint32_t initialized_table[CX7000_TABLE_WORDS] = {
    0x1357ace0, 0x2468bdf1, 0x55aa55aa, 0xaa55aa55, 1, 2, 3, 5,
    8, 13, 21, 34, 55, 89, 144, 233
};
std::uint32_t history[CX7000_HISTORY_WORDS];
std::uint32_t* table_pointer = initialized_table;
volatile std::uint64_t accumulated = 0x123456789ULL;
volatile std::uint32_t divisor = 37;
volatile float gain = 1.25f;
volatile std::uint32_t computations;
std::uint32_t constructor_stamp;

std::uint32_t mix(std::uint32_t value)
{
    value ^= value >> 13;
    value *= 0x85ebca6bU;
    return value ^ (value >> 16);
}
using Transform = std::uint32_t (*)(std::uint32_t);
Transform transform = mix;

struct StartupProbe {
    StartupProbe() { constructor_stamp = 0x12340000U | (initialized_table[0] & 0xffff); }
};
StartupProbe startup_probe;

struct Sequencer {
    std::uint32_t started, edge, position, failures;
    std::uint16_t pattern;

    void write(std::uint16_t value)
    {
        pattern = value;
        for (unsigned i = 0; i < 16; ++i) digitalWrite(cx7000::IoChannel<bool, true>{12 + i, std::uint16_t(12 + i)}, (value >> i) & 1);
    }
};
Sequencer sequencer;

void setup()
{
    for (unsigned i = 0; i < 16; ++i) {
        pinMode(cx7000::IoChannel<bool, true>{12 + i, std::uint16_t(12 + i)}, OUTPUT);
        pinMode(cx7000::IoChannel<bool, false>{12 + i, std::uint16_t(12 + i)}, INPUT);
    }
    if (constructor_stamp != 0x1234ace0U || table_pointer != initialized_table
        || table_pointer[1] != 0x2468bdf1U || transform(123) != mix(123)
        || initialized_table[CX7000_TABLE_WORDS - 1] || history[0] || history[CX7000_HISTORY_WORDS - 1]
        || accumulated != 0x123456789ULL || gain != 1.25f) {
        sequencer.failures = 1;
    }
    for (unsigned i = 16; i < CX7000_TABLE_WORDS; i += 257) {
        if (table_pointer[i]) sequencer.failures = 1;
    }
    sequencer.started = sequencer.edge = millis();
    sequencer.write(sequencer.failures ? 0 : 0xa55a);
}

void loop()
{
    // This has a guarded dynamic initializer and must run once after each
    // application start, including a restart without reloading module bytes.
    static std::uint32_t local_seed = table_pointer[1] ^ constructor_stamp;
    if (local_seed != (0x2468bdf1U ^ 0x1234ace0U)) sequencer.failures = 2;
    if (sequencer.failures) { sequencer.write(0); return; }

    std::uint16_t inputs = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (digitalRead(cx7000::IoChannel<bool, false>{12 + i, std::uint16_t(12 + i)})) inputs |= std::uint16_t(1U << i);
    }
    accumulated = accumulated + transform(inputs ^ table_pointer[computations & 255]);
    const auto dividend = accumulated;
    const auto denominator = divisor;
    const auto quotient = dividend / denominator;
    const float scaled = static_cast<float>(inputs) * gain + 0.5f;
    if (quotient * denominator > dividend || dividend - quotient * denominator >= denominator
        || std::uint32_t(scaled) != (std::uint32_t(inputs) * 5 + 2) / 4) {
        sequencer.failures = 3;
        sequencer.write(0);
        return;
    }
    history[computations & 127] = std::uint32_t(quotient) ^ std::uint32_t(scaled);
    computations = computations + 1;

    const auto now = millis();
    if (now - sequencer.started < 400) return;
    if (now - sequencer.edge >= 100) {
        sequencer.edge = now;
        sequencer.write(std::uint16_t(1U << sequencer.position));
        sequencer.position = (sequencer.position + 1) & 15;
    }
}
