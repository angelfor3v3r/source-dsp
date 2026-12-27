#include "active_random.hpp"

#include "pe_image.hpp"
#include "utility.hpp"

#include <cstdint>
#include <string_view>
#include <utility>
#include <Windows.h>

namespace source_dsp
{

namespace
{

thread_local Random *g_active_random{};

std::int32_t random_int(std::int32_t minimum, std::int32_t maximum)
{
    return maximum > minimum ? g_active_random->next(minimum, maximum) : minimum;
}

float random_float(float minimum, float maximum)
{
    return maximum > minimum ? g_active_random->next(minimum, maximum) : minimum;
}

bool replace_import(void **address, void *replacement) noexcept
{
    DWORD old_protection{};
    if (address == nullptr || VirtualProtect(address, sizeof(*address), PAGE_READWRITE, &old_protection) == FALSE)
    {
        return false;
    }

    *address = replacement;

    return VirtualProtect(address, sizeof(*address), old_protection, &old_protection) != FALSE;
}

} // namespace

bool redirect_random(const Image64 &image, std::string_view module_name) noexcept
{
    return replace_import(image.find_import(module_name, "RandomInt"), (void *)&random_int)
        && replace_import(image.find_import(module_name, "RandomFloat"), (void *)&random_float);
}

ActiveRandomScope::ActiveRandomScope(Random &random) noexcept : m_previous{std::exchange(g_active_random, &random)} {}

ActiveRandomScope::~ActiveRandomScope()
{
    g_active_random = m_previous;
}

} // namespace source_dsp
