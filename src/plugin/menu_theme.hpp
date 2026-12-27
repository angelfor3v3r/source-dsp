#pragma once

#include <memory>
#include <string>
#include <vector>
#include <Windows.h>

namespace source_dsp
{

struct MenuColors
{
    COLORREF background{};
    COLORREF text{};

    // For the item under the mouse.
    COLORREF selection{};

    COLORREF selected_text{};
    COLORREF heading_background{};
    COLORREF heading_text{};
    COLORREF tooltip_background{};
    COLORREF tooltip_text{};
};

// Draws the popup menus and tooltip of a window in the editor's colors. They're still native menus, so columns and arrow keys keep working.
class MenuTheme
{
public:
    MenuTheme(HWND window, const MenuColors &colors) noexcept;
    ~MenuTheme();

    MenuTheme(const MenuTheme &)             = delete;
    MenuTheme &operator= (const MenuTheme &) = delete;

    // Makes the menus and the tooltip as big as the editor. 1 is the normal size.
    void set_zoom(double zoom) noexcept;

private:
    struct Item
    {
        std::wstring text{};
        bool         is_heading{};
    };

    struct GdiDeleter
    {
        void operator() (HGDIOBJ object) const noexcept { DeleteObject(object); }
    };

    using GdiObject = std::unique_ptr<void, GdiDeleter>;

    static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR theme);

    int     scale(int pixels) const noexcept;
    void    style(HMENU menu) noexcept;
    void    split(HMENU menu) const noexcept;
    void    style_tooltip(HWND tooltip) noexcept;
    void    place_tooltip(HWND tooltip) const noexcept;
    SIZE    measure(const Item &item) const noexcept;
    void    draw(const DRAWITEMSTRUCT &drawn) const noexcept;
    LRESULT find_letter(HMENU menu, wchar_t letter) const noexcept;

    HWND              m_window{};
    double            m_zoom = 1.0;
    MenuColors        m_colors{};
    GdiObject         m_background{};
    GdiObject         m_font{};
    GdiObject         m_symbol_font{};
    HWND              m_tooltip{};
    GdiObject         m_tooltip_font{};
    std::vector<Item> m_items{};
};

} // namespace source_dsp
