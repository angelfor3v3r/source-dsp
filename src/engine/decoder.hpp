#pragma once

#include <Zydis/Zydis.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

namespace source_dsp
{

enum class Architecture : std::uint8_t
{
    X86 = 0,
    X64,
};

struct Instruction
{
    // Where it starts in the code that was decoded.
    std::size_t offset{};

    ZydisDecodedInstruction info{};

    // Zydis needs this to decode the operands.
    ZydisDecoderContext context{};
};

using Operands = std::array<ZydisDecodedOperand, ZYDIS_MAX_OPERAND_COUNT>;

// Decodes code from anywhere, no matter which architecture this process has.
class Decoder final
{
public:
    explicit Decoder(Architecture architecture) noexcept;

    // Returns the instruction that `code` starts with, or Zydis' error if it isn't a whole one.
    std::expected<Instruction, ZyanStatus> decode(std::span<const std::byte> code) const noexcept;

    // Decoding these takes a while, so `decode` leaves them out. `operand_count_visible` says how many there are.
    Operands decode_operands(const Instruction &instruction) const noexcept;

    // Calls `visit` with each instruction until that returns false, which isn't an error. Returns Zydis' error if it gets to something that isn't an
    // instruction, such as a jump table.
    template <class Visit>
    std::expected<void, ZyanStatus> for_each(std::span<const std::byte> code, Visit &&visit) const
    {
        for (std::size_t i{}; i < code.size();)
        {
            auto instruction = decode(code.subspan(i));
            if (!instruction)
            {
                return std::unexpected{instruction.error()};
            }

            instruction->offset = i;
            if (!visit(instruction.value()))
            {
                return {};
            }

            i += instruction->info.length;
        }

        return {};
    }

private:
    ZydisDecoder m_decoder{};
};

} // namespace source_dsp
