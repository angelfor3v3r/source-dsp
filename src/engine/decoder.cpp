#include "decoder.hpp"

#include <Zydis/Zydis.h>

#include <cstddef>
#include <expected>
#include <span>

namespace source_dsp
{

Decoder::Decoder(Architecture architecture) noexcept
{
    // This can only fail if the mode and the width don't fit together, and both of these do.
    if (architecture == Architecture::X64)
    {
        ZydisDecoderInit(&m_decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    }
    else
    {
        ZydisDecoderInit(&m_decoder, ZYDIS_MACHINE_MODE_LEGACY_32, ZYDIS_STACK_WIDTH_32);
    }
}

std::expected<Instruction, ZyanStatus> Decoder::decode(std::span<const std::byte> code) const noexcept
{
    std::expected<Instruction, ZyanStatus> instruction{};
    auto status = ZydisDecoderDecodeInstruction(&m_decoder, &instruction->context, code.data(), code.size(), &instruction->info);
    if (!ZYAN_SUCCESS(status))
    {
        instruction = std::unexpected{status};
    }

    return instruction;
}

Operands Decoder::decode_operands(const Instruction &instruction) const noexcept
{
    // This can't fail for an instruction that `decode` returned.
    Operands operands{};
    ZydisDecoderDecodeOperands(&m_decoder, &instruction.context, &instruction.info, operands.data(), instruction.info.operand_count_visible);

    return operands;
}

} // namespace source_dsp
