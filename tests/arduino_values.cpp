#include <cx7000/arduino.hpp>
#include <iostream>
#include <limits>
#include <stdexcept>
namespace
{
unsigned stores, faults;
std::uint64_t last_value, input;
void check(bool condition, const char *reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}
template <class T> void accepts(unsigned bits, T value)
{
    const auto before = stores, bad = faults;
    analogWrite(cx7000::IoChannel<T, true>{0, 0, 0, static_cast<std::uint16_t>(bits)}, value);
    check(stores == before + 1 && faults == bad, "valid typed output rejected");
}
template <class T> void rejects(unsigned bits, T value)
{
    const auto before = stores, bad = faults;
    analogWrite(cx7000::IoChannel<T, true>{0, 0, 0, static_cast<std::uint16_t>(bits)}, value);
    check(stores == before && faults == bad + 1, "out-of-range typed output was truncated or accepted");
}
} // namespace
namespace cx7000::detail
{
void sketch_invalid_value() { ++faults; }
void sketch_store(std::uint32_t, unsigned, std::uint64_t value)
{
    ++stores;
    last_value = value;
}
std::uint64_t sketch_load(std::uint32_t, unsigned, bool) { return input; }
} // namespace cx7000::detail
int main()
{
    try
    {
        accepts<std::uint8_t>(3, 7);
        rejects<std::uint8_t>(3, 8);
        rejects<std::uint8_t>(3, 255);
        accepts<std::int8_t>(4, -8);
        accepts<std::int8_t>(4, 7);
        rejects<std::int8_t>(4, -9);
        rejects<std::int8_t>(4, 8);
        accepts<std::int64_t>(64, std::numeric_limits<std::int64_t>::min());
        accepts<std::int64_t>(64, std::numeric_limits<std::int64_t>::max());
        accepts<std::uint64_t>(64, UINT64_MAX);
        accepts<std::uint64_t>(63, UINT64_MAX >> 1);
        rejects<std::uint64_t>(63, std::uint64_t{1} << 63);
        accepts<float>(32, 1.25F);
        check(last_value == 0x3fa00000U, "float output lost bit pattern");
        rejects<float>(16, 1.F);
        rejects<double>(32, 1.);
        rejects<std::uint8_t>(0, 0);
        rejects<std::uint8_t>(9, 0);
        input = 0xd;
        check(analogRead(cx7000::IoChannel<std::int8_t, false>{0, 0, 0, 4}) == -3,
              "partial signed input was not sign-extended");
        input = 0x3fa00000;
        check(analogRead(cx7000::IoChannel<float, false>{0, 0, 0}) == 1.25F, "float input lost bit pattern");
        std::cout << "Typed partial-width integer bounds, signed extension and floating bit patterns passed.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
