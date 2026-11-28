#include <cx7000/sketch.hpp>
#include "cx7000_io.hpp"

#include <cstddef>

class Blinky : public cx7000::Sketch {
public:
    Blinky(cx7000::SketchImage& image, std::uint32_t& edge) : Sketch(image), edge_(edge) {}

    void setup()
    {
        edge_ = millis();
        digitalWrite(cx7000::io::io_O1, cx7000::LOW);
    }

    void loop()
    {
        const auto now = millis();
        if (now - edge_ >= 500) {
            edge_ = now;
            digitalWrite(cx7000::io::io_O1, !digitalRead(cx7000::io::io_O1));
        }
    }

private:
    std::uint32_t& edge_;
};

#ifdef CX7000_WATCHDOG_REFERENCE
namespace {
struct ProcessImage {
    std::uint32_t command;
    volatile std::uint32_t reply;
    const volatile std::uint32_t inputs;
    volatile std::uint32_t outputs;
    std::uint8_t reserved[0x1ec - 16];
    std::uint32_t initialized, edge;
    std::uint8_t runtime_data[0x938 - 0x1f4];
    const volatile std::uint32_t clock_import;
};

static_assert(offsetof(ProcessImage, initialized) == 0x1ec);
static_assert(offsetof(ProcessImage, clock_import) == 0x938);
static_assert(cx7000::io::input_count == 8 && cx7000::io::output_count == 4);
using ReadClock = void (*)(std::uint32_t*);
constexpr unsigned input_base = 22, output_base = 17;
}

extern "C" void cx7000_sketch_cycle(ProcessImage* memory)
{
    const auto address = memory->clock_import;
    if (!address) {
        memory->outputs = 0;
        memory->reply = 0;
        memory->initialized = 0;
        return;
    }
    alignas(8) std::uint32_t timestamp[2]{};
    reinterpret_cast<ReadClock>(std::uintptr_t(address | 1))(timestamp);
    std::uint64_t inputs[8], outputs[4];
    const auto bitmap = memory->inputs;
    for (unsigned bit = 0; bit < 8; ++bit) inputs[bit] = (bitmap >> (input_base + bit)) & 1;
    for (unsigned bit = 0; bit < 4; ++bit) outputs[bit] = 0;
    outputs[0] = (memory->outputs >> output_base) & 1;
    cx7000::SketchImage image{inputs, outputs, timestamp[0]};
    Blinky sketch(image, memory->edge);
    if (!memory->initialized) {
        sketch.setup();
        memory->initialized = 1;
    }
    sketch.loop();
    const auto output = std::uint32_t(outputs[0] != 0) << output_base;
    memory->outputs = output;
    memory->reply = output;
}
#endif
