#include "games_page.hpp"

#include "effect/catalog.hpp"
#include "effect/presets.hpp"
#include "engine/steam.hpp"
#include "steam_controls.hpp"
#include "theme.hpp"

#include <vstgui/lib/controls/cbuttons.h>
#include <vstgui/lib/controls/ccontrol.h>
#include <vstgui/lib/crect.h>
#include <vstgui/lib/cviewcontainer.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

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
constexpr auto ROW_STEP   = 28.0;

// Where the columns start.
constexpr auto NAME_X  = 0.0;
constexpr auto USE_X   = 235.0;
constexpr auto OWNER_X = 545.0;
constexpr auto STATE_X = 670.0;
constexpr auto STEAM_X = 836.0;
constexpr auto END_X   = 950.0;

constexpr auto COLUMN_SPACE = 8.0;

// Lines a name without a check box up with the others.
constexpr auto CHECK_BOX_SPACE = 19.0;

constexpr std::array FREE_APPS{TEAM_FORTRESS_2_APP_ID, COUNTER_STRIKE_2_APP_ID, MOMENTUM_MOD_PLAYTEST_APP_ID};

auto cell(double left, double top, double next_left)
{
    return VSTGUI::CRect{left, top, next_left - COLUMN_SPACE, top + ROW_HEIGHT};
}

constexpr auto bit_of(PresetGame game) noexcept
{
    return 1u << (std::uint32_t)game;
}

// The base has the engine, and Team Fortress 2 goes before the SDK.
const char *use_of(std::uint32_t app_id, bool is_team_fortress_base) noexcept
{
    switch (app_id)
    {
    case SOURCE_SDK_APP_ID: return is_team_fortress_base ? "Not needed, Team Fortress 2 is the base" : "The base, so nothing works without it";

    case TEAM_FORTRESS_2_APP_ID: return is_team_fortress_base ? "The base, so nothing works without it" : "Extra presets, and it can be the base";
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

GamesPage::GamesPage(const Theme &theme, std::function<void(std::uint32_t)> on_hide) : CViewContainer{{}}, m_on_hide{std::move(on_hide)}
{
    auto top     = 0.0;
    auto add_row = [&](std::string_view name, std::uint32_t app_id, std::uint32_t games)
    {
        Row row{.app_id = app_id, .games = games};
        if (games == 0)
        {
            add_steam_label(*this, theme, name, cell(NAME_X + CHECK_BOX_SPACE, top, USE_X), theme.bright_text);
        }
        else
        {
            row.check_box = add_steam_control<VSTGUI::CCheckBox>(*this, theme, "SteamCheckBox", cell(NAME_X, top, USE_X));
            row.check_box->setTitle(std::string{name}.c_str());
            row.check_box->setTooltipText("Shows its presets in the menu.");
            row.check_box->registerControlListener(this);
        }

        row.use          = add_steam_label(*this, theme, "", cell(USE_X, top, OWNER_X), theme.dim_text);
        row.owner        = add_steam_label(*this, theme, "", cell(OWNER_X, top, STATE_X), theme.text);
        row.state        = add_steam_label(*this, theme, "", cell(STATE_X, top, STEAM_X), theme.text);
        row.steam_button = add_steam_control<VSTGUI::CTextButton>(*this, theme, "SteamButton", cell(STEAM_X, top, END_X + COLUMN_SPACE));
        row.steam_button->registerControlListener(this);
        m_rows.emplace_back(row);
        top += ROW_STEP;
    };

    auto  sources = preset_sources();
    auto &sdk     = sources[(std::size_t)PresetGame::Source];
    add_row(sdk.name, sdk.app_id, bit_of(PresetGame::Source));

    for (std::size_t i{}; i < sources.size(); ++i)
    {
        auto game = (PresetGame)i;
        if (game != PresetGame::Source)
        {
            // Team Fortress 2 is always the base when it's installed, so the engine's presets come from it.
            bool has_engine = game == PresetGame::TeamFortress2;
            add_row(sources[i].name, sources[i].app_id, bit_of(game) | (has_engine ? bit_of(PresetGame::Source) : 0));
        }
    }

    add_row("Garry's Mod", GARRYS_MOD_APP_ID, 0);

    m_note = add_steam_label(*this, theme, "", cell(NAME_X, top + COLUMN_SPACE, END_X), theme.dim_text);
}

void GamesPage::refresh(std::uint32_t hidden_games)
{
    m_hidden_games             = hidden_games;
    bool is_team_fortress_base = find_steam_app(TEAM_FORTRESS_2_APP_ID).has_value();
    auto owned_apps            = find_owned_apps();
    m_note->setText(
        owned_apps ? "Unchecked games don't show their presets in the menu. Restart your DAW after installing a game, so the plugin can load it."
                   : owned_apps.error().c_str()
    );
    for (auto &&row : m_rows)
    {
        // Every Steam account has the SDK, and it has no store page.
        bool is_sdk  = row.app_id == SOURCE_SDK_APP_ID;
        row.is_owned = is_sdk || (owned_apps && owned_apps->contains(row.app_id));

        bool is_free = std::ranges::contains(FREE_APPS, row.app_id);
        row.use->setText(use_of(row.app_id, is_team_fortress_base));
        row.owner->setText(!owned_apps ? "" : row.is_owned ? "Owned" : is_free ? "Not owned (free)" : "Not owned");

        auto game       = find_steam_app(row.app_id);
        bool is_damaged = !game && !game.error().is_missing;
        row.state->setText(game ? "Source: Steam" : is_damaged ? "Damaged" : "Not installed");
        row.state->setTooltipText(is_damaged ? game.error().message.c_str() : nullptr);

        bool is_unused = is_sdk && is_team_fortress_base;
        row.steam_button->setVisible(!game && !is_unused);
        row.steam_button->setTitle(row.is_owned ? "Install in Steam" : "Store page");

        if (row.check_box != nullptr)
        {
            bool is_used = game && !is_unused;
            row.check_box->setValue(is_used && (hidden_games & row.games) == 0 ? row.check_box->getMax() : row.check_box->getMin());
            set_enabled(row.check_box, is_used);
        }
    }

    invalid();
}

void GamesPage::valueChanged(VSTGUI::CControl *control)
{
    auto row = std::ranges::find_if(m_rows, [&](auto &&candidate) { return control == candidate.check_box || control == candidate.steam_button; });
    if (row == m_rows.end())
    {
        return;
    }

    bool is_on = control->getValue() == control->getMax();
    if (control == row->check_box)
    {
        m_hidden_games = is_on ? m_hidden_games & ~row->games : m_hidden_games | row->games;
        m_on_hide(m_hidden_games);

        return;
    }

    // A button also reports when it goes back up.
    if (!is_on)
    {
        return;
    }

    // Asking Steam to install a free game could add it to the account, so games that aren't in the library only open their store page.
    auto address = row->is_owned ? std::format(L"steam://install/{}", row->app_id) : std::format(L"steam://store/{}", store_app_of(row->app_id));
    ShellExecute(nullptr, L"open", address.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace source_dsp
