#include <bit>
#include <cx7000/native_exception.hpp>
#include <iostream>
#include <stdexcept>

namespace
{
using cx7000::detail::NativeSavedContext;
void check(bool condition, const char *reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}
std::uint64_t bits(double value) { return std::bit_cast<std::uint64_t>(value); }
void normal(void *) {}
__attribute__((noinline, optimize("no-optimize-sibling-calls")))
void abort_nested(void *argument)
{
    // The compiler normally restores all of these from this function's frame.
    // Nonlocal recovery must restore the caller instead, bypassing that frame.
    asm volatile("movs r4, #4\n\tmovs r5, #5\n\tmovs r6, #6\n\tmovs r7, #7\n\t"
                 "movs r8, #8\n\tmovs r9, #9\n\tmovs r10, #10\n\tmovs r11, #11\n\t"
                 "movs r0, #0\n\tvmov d8, r0, r0\n\tvmov d9, r0, r0\n\tvmov d10, r0, r0\n\tvmov d11, r0, r0\n\t"
                 "vmov d12, r0, r0\n\tvmov d13, r0, r0\n\tvmov d14, r0, r0\n\tvmov d15, r0, r0\n\tvmsr fpscr, r0" ::
                     : "r0", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "d8", "d9", "d10", "d11", "d12", "d13",
                       "d14", "d15", "memory");
    cx7000_native_protected_abort(static_cast<NativeSavedContext *>(argument), 1);
}
__attribute__((noinline, optimize("no-optimize-sibling-calls")))
void nesting(void *argument)
{
    volatile unsigned padding[128]{};
    padding[99] = 17;
    asm volatile("" :: "m"(padding) : "memory");
    abort_nested(argument);
}
void verify(bool abort)
{
    NativeSavedContext state{};
    register std::uint32_t a asm("r4") = 0x10203040, b asm("r5") = 0x21314151, c asm("r6") = 0x32425262,
                             d asm("r7") = 0x43536373;
    register std::uint32_t e asm("r8") = 0x54647484, f asm("r9") = 0x65758595, g asm("r10") = 0x768696a6,
                             h asm("r11") = 0x8797a7b7;
    register double p asm("d8") = std::bit_cast<double>(0x1020304050607080ULL),
                      q asm("d9") = std::bit_cast<double>(0x2131415161718191ULL);
    register double r asm("d10") = std::bit_cast<double>(0x32425262728292a2ULL),
                      s asm("d11") = std::bit_cast<double>(0x435363738393a3b3ULL);
    register double t asm("d12") = std::bit_cast<double>(0x5464748494a4b4c4ULL),
                      u asm("d13") = std::bit_cast<double>(0x65758595a5b5c5d5ULL);
    register double v asm("d14") = std::bit_cast<double>(0x768696a6b6c6d6e6ULL),
                      w asm("d15") = std::bit_cast<double>(0x8797a7b7c7d7e7f7ULL);
    asm volatile("" : "+r"(a), "+r"(b), "+r"(c), "+r"(d), "+r"(e), "+r"(f), "+r"(g), "+r"(h));
    asm volatile("" : "+w"(p), "+w"(q), "+w"(r), "+w"(s), "+w"(t), "+w"(u), "+w"(v), "+w"(w));
    std::uint32_t before_sp;
    asm volatile("mov %0, sp" : "=r"(before_sp));
    std::uint32_t original_fpscr;
    asm volatile("vmrs %0, fpscr" : "=r"(original_fpscr));
    const std::uint32_t requested_fpscr = (original_fpscr & ~0x00c00000U) | 0x00400000U;
    asm volatile("vmsr fpscr, %0" ::"r"(requested_fpscr));
    const auto result = cx7000_native_protected_call(&state, abort ? nesting : normal, &state);
    asm volatile("" : "+r"(a), "+r"(b), "+r"(c), "+r"(d), "+r"(e), "+r"(f), "+r"(g), "+r"(h));
    asm volatile("" : "+w"(p), "+w"(q), "+w"(r), "+w"(s), "+w"(t), "+w"(u), "+w"(v), "+w"(w));
    std::uint32_t after_sp;
    asm volatile("mov %0, sp" : "=r"(after_sp));
    std::uint32_t after_fpscr;
    asm volatile("vmrs %0, fpscr" : "=r"(after_fpscr));
    asm volatile("vmsr fpscr, %0" ::"r"(original_fpscr));
    check(after_fpscr == requested_fpscr, "FP status/control register not restored");
    check(result == (abort ? 1U : 0U) && before_sp == after_sp, "nonlocal return result or stack failed");
    check(a == 0x10203040 && b == 0x21314151 && c == 0x32425262 && d == 0x43536373 && e == 0x54647484 &&
              f == 0x65758595 && g == 0x768696a6 && h == 0x8797a7b7,
          "ARM callee registers not restored");
    check(bits(p) == 0x1020304050607080ULL && bits(q) == 0x2131415161718191ULL && bits(r) == 0x32425262728292a2ULL &&
              bits(s) == 0x435363738393a3b3ULL && bits(t) == 0x5464748494a4b4c4ULL &&
              bits(u) == 0x65758595a5b5c5d5ULL && bits(v) == 0x768696a6b6c6d6e6ULL && bits(w) == 0x8797a7b7c7d7e7f7ULL,
          "FP callee registers not restored");
}
} // namespace
int main()
{
    try
    {
        for (unsigned i = 0; i < 1000; ++i)
        {
            verify(false);
            verify(true);
        }
        std::cout << "Scoped ARM nonlocal return restores SP, r4-r11, d8-d15 and FPSCR across nested frames.\n";
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
