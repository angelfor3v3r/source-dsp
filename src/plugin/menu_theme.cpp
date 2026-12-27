#include "menu_theme.hpp"

// The other Windows headers need this one first.
// clang-format off
#include <Windows.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cmath>
#include <CommCtrl.h>
#include <cstddef>
#include <cwctype>
#include <string>
#include <utility>
#include <Uxtheme.h>
#include <vector>

namespace source_dsp
{

namespace
{

constexpr auto FONT_PIXELS    = 13;
constexpr auto SYMBOL_PIXELS  = 14;
constexpr auto ROW_PADDING    = 2;
constexpr auto HEADING_INDENT = 6;
constexpr auto ITEM_INDENT    = 18;
constexpr auto MARK_INDENT    = 2;
constexpr auto TOOLTIP_WIDTH  = 320;
constexpr auto TOOLTIP_OFFSET = 20;
// Longer menus get another column, so they don't go from the top of the screen to the bottom.
constexpr auto MENU_HEIGHT = 0.65;

auto create_font(const wchar_t *name, int pixels, DWORD charset) noexcept
{
    return CreateFont(-pixels, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, charset, 0, 0, NONANTIALIASED_QUALITY, 0, name);
}

// The part of a screen that the taskbar doesn't cover.
auto work_area(HMONITOR monitor) noexcept
{
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfo(monitor, &info);

    return info.rcWork;
}

} // namespace

MenuTheme::MenuTheme(HWND window, const MenuColors &colors) noexcept :
    m_window{window}, m_colors{colors}, m_background{CreateSolidBrush(colors.background)}
{
    SetWindowSubclass(m_window, on_message, 0, (DWORD_PTR)this);
}

MenuTheme::~MenuTheme()
{
    RemoveWindowSubclass(m_window, on_message, 0);
}

LRESULT CALLBACK MenuTheme::on_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR theme)
{
    auto &self = *(MenuTheme *)theme;
    switch (message)
    {
    case WM_ENTERMENULOOP:
    {
        self.m_items.clear();

        break;
    }

    case WM_INITMENUPOPUP:
    {
        self.style((HMENU)wparam);

        return 0;
    }

    case WM_MEASUREITEM:
    {
        auto &measured = *(MEASUREITEMSTRUCT *)lparam;
        if (measured.CtlType == ODT_MENU)
        {
            auto size           = self.measure(self.m_items[measured.itemData]);
            measured.itemWidth  = (UINT)size.cx;
            measured.itemHeight = (UINT)size.cy;

            return TRUE;
        }

        break;
    }

    case WM_DRAWITEM:
    {
        auto &drawn = *(const DRAWITEMSTRUCT *)lparam;
        if (drawn.CtlType == ODT_MENU)
        {
            self.draw(drawn);

            return TRUE;
        }

        break;
    }

    case WM_NOTIFY:
    {
        auto &notification = *(const NMHDR *)lparam;
        if (notification.code == TTN_SHOW)
        {
            self.style_tooltip(notification.hwndFrom);
            self.place_tooltip(notification.hwndFrom);

            // Windows moves the tooltip back without this.
            return TRUE;
        }

        break;
    }

    case WM_MENUCHAR: return self.find_letter((HMENU)lparam, (wchar_t)LOWORD(wparam));

    default: break;
    }

    return DefSubclassProc(window, message, wparam, lparam);
}

void MenuTheme::set_zoom(double zoom) noexcept
{
    m_zoom = zoom;
    // The tooltip gets its font the next time it shows.
    m_tooltip = nullptr;
}

int MenuTheme::scale(int pixels) const noexcept
{
    return (int)std::lround(pixels * m_zoom * GetDpiForWindow(m_window) / USER_DEFAULT_SCREEN_DPI);
}

// Takes over every item right before the menu opens. Submenus add to the same list, since their parent is still on the screen.
void MenuTheme::style(HMENU menu) noexcept
{
    m_font.reset(create_font(L"Tahoma", scale(FONT_PIXELS), DEFAULT_CHARSET));
    m_symbol_font.reset(create_font(L"Marlett", scale(SYMBOL_PIXELS), SYMBOL_CHARSET));

    MENUINFO menu_info{};
    menu_info.cbSize  = sizeof(menu_info);
    menu_info.fMask   = MIM_BACKGROUND | MIM_STYLE;
    menu_info.dwStyle = MNS_NOCHECK;
    menu_info.hbrBack = (HBRUSH)m_background.get();
    SetMenuInfo(menu, &menu_info);

    for (UINT i{}; i < (UINT)GetMenuItemCount(menu); ++i)
    {
        std::array<wchar_t, 128> text{};
        MENUITEMINFO             info{};
        info.cbSize     = sizeof(info);
        info.fMask      = MIIM_STRING | MIIM_FTYPE | MIIM_STATE;
        info.dwTypeData = text.data();
        info.cch        = text.size();
        GetMenuItemInfo(menu, i, TRUE, &info);
        // A submenu that opens again is already done.
        if ((info.fType & (MFT_SEPARATOR | MFT_OWNERDRAW)) != 0)
        {
            continue;
        }

        info.fMask      = MIIM_FTYPE | MIIM_DATA;
        info.fType      = MFT_OWNERDRAW;
        info.dwItemData = m_items.size();
        SetMenuItemInfo(menu, i, TRUE, &info);

        // VSTGUI makes a heading a disabled item.
        m_items.emplace_back(text.data(), (info.fState & MFS_DISABLED) != 0);
    }

    split(menu);
}

// Splits a long menu into columns that fit the screen. VSTGUI can do that too, but not with 160 items or more.
void MenuTheme::split(HMENU menu) const noexcept
{
    struct Row
    {
        SIZE size{};
        bool is_heading{};
    };

    std::vector<Row> rows((std::size_t)std::max(GetMenuItemCount(menu), 0));
    LONG             row_height = 1;
    for (std::size_t i{}; i < rows.size(); ++i)
    {
        MENUITEMINFO info{};
        info.cbSize = sizeof(info);
        info.fMask  = MIIM_FTYPE | MIIM_DATA;
        GetMenuItemInfo(menu, (UINT)i, TRUE, &info);
        if ((info.fType & MFT_OWNERDRAW) == 0)
        {
            continue;
        }

        auto &item = m_items[info.dwItemData];
        rows[i]    = {.size = measure(item), .is_heading = item.is_heading};
        row_height = std::max(row_height, rows[i].size.cy);
    }

    // Adds columns until the menu is short enough, or until there's no room for another one.
    auto                     screen     = work_area(MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST));
    auto                     max_width  = screen.right - screen.left;
    auto                     max_height = (LONG)((screen.bottom - screen.top) * MENU_HEIGHT);
    std::vector<std::size_t> breaks{};
    for (std::size_t columns = 1; columns <= rows.size(); ++columns)
    {
        std::vector<std::size_t> new_breaks{};
        std::size_t              column_rows = (rows.size() + columns - 1) / columns;
        LONG                     menu_width{};
        LONG                     column_width{};
        for (std::size_t i{}, row{}; i < rows.size(); ++i, ++row)
        {
            // A heading belongs above its items, so it can't be the last one in a column.
            if (row > 0 && (row == column_rows || (row == column_rows - 1 && rows[i].is_heading)) && new_breaks.size() + 1 < columns)
            {
                new_breaks.emplace_back(i);
                menu_width   += column_width;
                column_width  = 0;
                row           = 0;
            }

            // Windows adds room for a check mark.
            column_width = std::max(column_width, rows[i].size.cx + GetSystemMetrics(SM_CXMENUCHECK));
        }

        if (columns > 1 && menu_width + column_width > max_width)
        {
            break;
        }

        breaks = std::move(new_breaks);
        if ((LONG)column_rows * row_height <= max_height)
        {
            break;
        }
    }

    for (auto &&position : breaks)
    {
        // The other kind of break draws a line that doesn't fit the colors.
        MENUITEMINFO info{};
        info.cbSize = sizeof(info);
        info.fMask  = MIIM_FTYPE;
        info.fType  = MFT_OWNERDRAW | MFT_MENUBREAK;
        SetMenuItemInfo(menu, (UINT)position, TRUE, &info);
    }
}

// VSTGUI makes one tooltip and reuses it. Windows ignores its colors unless the theme is off.
void MenuTheme::style_tooltip(HWND tooltip) noexcept
{
    if (tooltip == m_tooltip)
    {
        return;
    }

    m_tooltip = tooltip;
    m_tooltip_font.reset(create_font(L"Tahoma", scale(FONT_PIXELS), DEFAULT_CHARSET));
    SetWindowTheme(tooltip, L"", L"");
    SendMessage(tooltip, TTM_SETTIPBKCOLOR, m_colors.tooltip_background, 0);
    SendMessage(tooltip, TTM_SETTIPTEXTCOLOR, m_colors.tooltip_text, 0);
    SendMessage(tooltip, WM_SETFONT, (WPARAM)m_tooltip_font.get(), FALSE);
}

// VSTGUI puts the whole text on one line, and Windows picks the size before our font is set. This wraps the text and makes the tooltip fit it.
void MenuTheme::place_tooltip(HWND tooltip) const noexcept
{
    SendMessage(tooltip, TTM_SETMAXTIPWIDTH, 0, scale(TOOLTIP_WIDTH));

    TTTOOLINFO tool{};
    tool.cbSize = sizeof(tool);
    SendMessage(tooltip, TTM_GETCURRENTTOOL, 0, (LPARAM)&tool);

    auto size   = (DWORD)SendMessage(tooltip, TTM_GETBUBBLESIZE, 0, (LPARAM)&tool);
    auto width  = (LONG)LOWORD(size);
    auto height = (LONG)HIWORD(size);

    POINT cursor{};
    GetCursorPos(&cursor);

    // Goes above the mouse if there's no room below.
    auto screen = work_area(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST));
    auto offset = (LONG)scale(TOOLTIP_OFFSET);
    auto left   = std::max(screen.left, std::min(cursor.x, screen.right - width));
    auto top    = cursor.y + offset + height <= screen.bottom ? cursor.y + offset : cursor.y - height - offset / 2;
    // DAWs can keep the plugin's window on top, so the tooltip has to be as well.
    SetWindowPos(tooltip, HWND_TOPMOST, left, top, width, height, SWP_NOACTIVATE);
}

SIZE MenuTheme::measure(const Item &item) const noexcept
{
    HDC  dc       = GetDC(m_window);
    auto previous = SelectObject(dc, m_font.get());
    SIZE size{};
    GetTextExtentPoint32(dc, item.text.data(), (int)item.text.size(), &size);
    SelectObject(dc, previous);
    ReleaseDC(m_window, dc);

    return {size.cx + scale(ITEM_INDENT * 2), size.cy + scale(ROW_PADDING * 2)};
}

void MenuTheme::draw(const DRAWITEMSTRUCT &drawn) const noexcept
{
    auto &item        = m_items[drawn.itemData];
    bool  is_selected = !item.is_heading && (drawn.itemState & ODS_SELECTED) != 0;
    auto  background  = item.is_heading ? m_colors.heading_background : is_selected ? m_colors.selection : m_colors.background;
    auto  text        = item.is_heading ? m_colors.heading_text : is_selected ? m_colors.selected_text : m_colors.text;
    HDC   dc          = drawn.hDC;
    int   state       = SaveDC(dc);
    SetDCBrushColor(dc, background);
    FillRect(dc, &drawn.rcItem, (HBRUSH)GetStockObject(DC_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);

    auto draw_text = [&](const std::wstring &string, HGDIOBJ font, int indent) noexcept
    {
        auto area  = drawn.rcItem;
        area.left += scale(indent);
        SelectObject(dc, font);
        DrawText(dc, string.data(), (int)string.size(), &area, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    };

    bool is_checked = (drawn.itemState & ODS_CHECKED) != 0;
    if (is_checked)
    {
        // Marlett's check mark.
        draw_text(L"a", m_symbol_font.get(), MARK_INDENT);
    }

    draw_text(item.text, m_font.get(), item.is_heading ? HEADING_INDENT : ITEM_INDENT);
    RestoreDC(dc, state);
}

// Windows can't read the text of items it doesn't draw, so jumping to the next item that starts with a letter happens here.
LRESULT MenuTheme::find_letter(HMENU menu, wchar_t letter) const noexcept
{
    auto count    = (UINT)GetMenuItemCount(menu);
    auto selected = count - 1;
    for (UINT i{}; i < count; ++i)
    {
        if ((GetMenuState(menu, i, MF_BYPOSITION) & MF_HILITE) != 0)
        {
            selected = i;
        }
    }

    for (UINT i = 1; i <= count; ++i)
    {
        auto         position = (selected + i) % count;
        MENUITEMINFO info{};
        info.cbSize = sizeof(info);
        info.fMask  = MIIM_FTYPE | MIIM_DATA;
        GetMenuItemInfo(menu, position, TRUE, &info);
        if ((info.fType & MFT_OWNERDRAW) == 0)
        {
            continue;
        }

        auto &item = m_items[info.dwItemData];
        if (!item.is_heading && !item.text.empty() && std::towupper(item.text[0]) == std::towupper(letter))
        {
            return MAKELRESULT(position, MNC_SELECT);
        }
    }

    return MAKELRESULT(0, MNC_IGNORE);
}

} // namespace source_dsp
