#pragma once

#include "pe_image.hpp"
#include "utility.hpp"

#include <string_view>

namespace source_dsp
{

// The games get random numbers from a DLL that every copy shares. This makes one of our copies use the active generator instead. Returns false if the
// copy doesn't get its random numbers from `module_name`.
bool redirect_random(const Image64 &image, std::string_view module_name) noexcept;

// Picks the generator for everything this thread runs in a redirected DLL.
class ActiveRandomScope
{
public:
    explicit ActiveRandomScope(Random &random) noexcept;
    ~ActiveRandomScope();

    ActiveRandomScope(const ActiveRandomScope &)             = delete;
    ActiveRandomScope &operator= (const ActiveRandomScope &) = delete;

private:
    Random *m_previous{};
};

} // namespace source_dsp
