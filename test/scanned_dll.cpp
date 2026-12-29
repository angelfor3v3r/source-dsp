// A 32-bit DLL that `pe_image_test.cpp` searches. It never runs, so the values in here are how the test recognizes things.

#include <cstdint>
#include <Windows.h>

namespace scanned
{

struct First
{
    virtual ~First() = default;

    std::int32_t value{0x1111};
};

struct Second
{
    virtual ~Second() = default;

    std::int32_t value{0x2222};
};

struct Both final : First,
                    Second
{};

template <class T, class Other = unsigned int>
struct Template
{
    virtual ~Template() = default;

    std::int32_t value{0x3333};
};

} // namespace scanned

// This looks like a vtable of `Both`, but there's no function in it. There's another one like this in the code.
asm(".section .rdata,\"dr\"\n"
    ".p2align 2\n"
    ".long \"??_R4Both@scanned@@6BFirst@1@@\"\n"
    ".long 0x12345678\n"
    ".text\n");

extern "C"
{
    __declspec(dllexport) constinit scanned::Both                       both{};
    __declspec(dllexport) constinit scanned::Template<scanned::First *> of_template{};
    __declspec(dllexport) extern const char                             TEXT_TO_USE[] = "a text to look for";

    // Each of these uses the text once. The `nop` after it has a number, so the test knows where it should end.
    __declspec(dllexport) __declspec(naked) void use_text()
    {
        asm("pushl $_TEXT_TO_USE\n nopl 0x51110001(%eax)\n"
            "movl $_TEXT_TO_USE, %ecx\n nopl 0x51110002(%eax)\n"
            "cmpb $0x61, _TEXT_TO_USE\n nopl 0x51110003(%eax)\n"
            "cmpw $0x2061, _TEXT_TO_USE\n nopl 0x51110004(%eax)\n"
            "cmpl $0x65742061, _TEXT_TO_USE\n nopl 0x51110005(%eax)\n"
            "movl $_TEXT_TO_USE, 0x10(%esp)\n nopl 0x51110006(%eax)\n"
            "ret\n"
            // The test replaces both of these numbers with the text's address, but neither instruction uses it. The first is a `call`, and the second
            // is an `add` that would look like a `mov` with the address if you decode it from its third byte.
            ".byte 0xE8\n .long 0x51115111\n"
            ".byte 0x81, 0x80, 0x8B, 0x0D\n .long 0x51115111\n .short 0\n"
            // The same fake vtable of `Both`, but in the code.
            ".p2align 2\n"
            ".long \"??_R4Both@scanned@@6BFirst@1@@\"\n"
            ".long 0x12345678");
    }
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, void *)
{
    return GetTickCount() != 0;
}
