#include <cx7000/arduino.hpp>

// One binary payload, stored on the real CX7000 NOVRAM through native SPI.
// A newly authorized reservation contains zero bytes. The application owns
// its schema and nonzero defaults; change the stable identity for a new format.
#ifndef CX7000_RETAIN_ID
#define CX7000_RETAIN_ID "open-cx7000/counter-v1"
#endif
CX_RETAIN_RESERVE(128, CX7000_RETAIN_ID);

struct SavedCounter
{
    std::uint32_t magic, version, value;
};
constexpr std::uint32_t saved_magic = 0x43584331;
std::uint32_t counter, constructor_value, constructor_calls;
bool save, invalid_store;
CX_EXPORT(counter);
CX_EXPORT(save);
CX_EXPORT(invalid_store);
CX_EXPORT_READONLY(constructor_value);
CX_EXPORT_READONLY(constructor_calls);
struct RestoreProbe
{
    RestoreProbe()
    {
        ++constructor_calls;
        retainLoad(constructor_value, 8); // Constructors run only after storage is ready.
    }
};
RestoreProbe restore_probe;
void setup()
{
    SavedCounter state{};
    if (!retainLoad(state))
        return;
    if (state.magic != saved_magic || state.version != 1)
    {
        state = {saved_magic, 1, 42};
        if (!retainStore(state))
            return;
    }
    counter = state.value;
    logValue("restored counter", counter);
}
void loop()
{
    if (invalid_store)
    {
        retainStore(counter, 127);
        return;
    }
    if (!save)
        return;
    save = false;
    const SavedCounter next{saved_magic, 1, counter + 1};
    if (retainStore(next))
    {
        counter = next.value;
        logValue("saved counter", counter);
    }
}
