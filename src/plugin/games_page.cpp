#include "games_page.hpp"

#include "effect/catalog.hpp"
#include "engine/steam.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"

#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cviewcontainer.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string_view>

// The other Windows headers need this one first.
// clang-format off
#include <Windows.h>
#include <shellapi.h>
// clang-format on

namespace source_dsp
{

namespace
{

constexpr auto ROW_HEIGHT = 24.0;
constexpr auto ROW_STEP   = 30.0;

// Where the columns start.
constexpr auto NAME_X  = 0.0;
constexpr auto USE_X   = 170.0;
constexpr auto OWNER_X = 480.0;
constexpr auto STATE_X = 610.0;
constexpr auto STEAM_X = 836.0;
constexpr auto END_X   = 950.0;

constexpr auto COLUMN_SPACE = 8.0;

constexpr std::array FREE_APPS{TEAM_FORTRESS_2_APP_ID, COUNTER_STRIKE_2_APP_ID, MOMENTUM_MOD_PLAYTEST_APP_ID};

auto cell(double left, double top, double next_left)
{
    return VSTGUI::CRect{left, top, next_left - COLUMN_SPACE, top + ROW_HEIGHT};
}

std::string_view use_of(std::uint32_t app_id) noexcept
{
    switch (app_id)
    {
    case TEAM_FORTRESS_2_APP_ID: return "The engine, so nothing works without it";
    case GARRYS_MOD_APP_ID:      return "Voice's Speex codec";
    case HALF_LIFE_ALYX_APP_ID:  return "Presets, if you have Counter-Strike 2 or Deadlock";
    default:                     return "Presets";
    }
}

// A playtest doesn't have its own store page. People join it on the one of the game.
auto store_app_of(std::uint32_t app_id) noexcept
{
    return app_id == MOMENTUM_MOD_PLAYTEST_APP_ID ? MOMENTUM_MOD_APP_ID : app_id;
}

} // namespace

GamesPage::GamesPage(const Theme &theme) : CViewContainer{{}}
{
    auto top     = 0.0;
    auto add_row = [&](std::string_view name, std::uint32_t app_id)
    {
        add_steam_label(*this, theme, name, cell(NAME_X, top, USE_X), theme.bright_text);
        add_steam_label(*this, theme, use_of(app_id), cell(USE_X, top, OWNER_X), theme.dim_text);

        Row row{.app_id = app_id};
        row.owner        = add_steam_label(*this, theme, "", cell(OWNER_X, top, STATE_X), theme.text);
        row.state        = add_steam_label(*this, theme, "", cell(STATE_X, top, STEAM_X), theme.text);
        row.steam_button = add_steam_control<VSTGUI::CTextButton>(*this, theme, "SteamButton", cell(STEAM_X, top, END_X + COLUMN_SPACE));
        row.steam_button->registerControlListener(this);
        m_rows.emplace_back(row);
        top += ROW_STEP;
    };

    for (auto &&source : preset_sources())
    {
        add_row(source.name, source.app_id);
    }

    add_row("Garry's Mod", GARRYS_MOD_APP_ID);

    m_note = add_steam_label(*this, theme, "", cell(NAME_X, top + COLUMN_SPACE, END_X), theme.dim_text);
}

void GamesPage::refresh()
{
    auto owned_apps = find_owned_apps();
    m_note->setText(owned_apps ? "Restart your DAW after installing a game, so the plugin can load it." : owned_apps.error().c_str());
    for (auto &&row : m_rows)
    {
        row.is_owned = owned_apps && owned_apps->contains(row.app_id);

        bool is_free = std::ranges::contains(FREE_APPS, row.app_id);
        row.owner->setText(!owned_apps ? "" : row.is_owned ? "Owned" : is_free ? "Not owned (free)" : "Not owned");

        auto game       = find_steam_app(row.app_id);
        bool is_damaged = !game && !game.error().is_missing;
        row.state->setText(game ? "Source: Steam" : is_damaged ? "Damaged" : "Not installed");
        row.state->setTooltipText(is_damaged ? game.error().message.c_str() : nullptr);
        row.steam_button->setVisible(!game);
        row.steam_button->setTitle(row.is_owned ? "Install in Steam" : "Store page");
    }

    invalid();
}

void GamesPage::valueChanged(VSTGUI::CControl *control)
{
    // A button also reports when it goes back up.
    auto row = std::ranges::find(m_rows, control, &Row::steam_button);
    if (row == m_rows.end() || control->getValue() != control->getMax())
    {
        return;
    }

    // Asking Steam to install a free game could add it to the account, so games that aren't in the library only open their store page.
    auto address = row->is_owned ? std::format(L"steam://install/{}", row->app_id) : std::format(L"steam://store/{}", store_app_of(row->app_id));
    ShellExecute(nullptr, L"open", address.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace source_dsp
