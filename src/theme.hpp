#pragma once

#include "model.hpp" // GRAPH_COLOR_COUNT

#include "imgui.h"

#include <cstdint>
#include <string>

// The look of the app, from dev-standards/themes: Dear ImGui's colours and shapes, plus what we
// draw ourselves (the canvas behind the diff and its pattern, Git status colours, a Japanese
// name in the title row). Picked in Settings and saved by key in settings.toml.

enum class Theme
{
    MATSURI,  // festival night: navy, lantern colours, shippo rings (default)
    GRAPHITE, // neutral dark, blue accent
    DAYLIGHT, // light grey, like Windows 11 apps, blue accent
    WASHI,    // warm paper, a seal's red as accent
};

constexpr int THEME_COUNT = 4;
constexpr Theme DEFAULT_THEME = Theme::MATSURI;

// What is drawn behind the diff area when it has no content.
enum class ThemePattern
{
    NONE,
    SHIPPO, // interlocking rings with a dot in each gap
};

// The UI font: Segoe UI, or UD Digi Kyokasho (a Japanese textbook font). Both ship with Windows.
enum class ThemeFont
{
    SEGOE,
    TEXTBOOK,
};

constexpr int THEME_FONT_COUNT = 2;

// The current theme's colours beyond Dear ImGui's style.
struct ThemeColors
{
    bool is_light = false;
    ImU32 window_button_hover = 0; // minimize and maximize; close is always Windows' red
    ImU32 viewer = 0;           // the canvas behind the diff
    ImU32 hint = 0;             // text on the empty canvas
    ImU32 accent = 0;
    ThemePattern pattern = ThemePattern::NONE;
    ImU32 pattern_color = 0;
    ImU32 pattern_accent = 0;
    ThemeFont font = ThemeFont::SEGOE;
    const char* title = ""; // a name in the middle of the title row, or empty

    // Git states
    ImVec4 conflicted;
    ImVec4 deleted;
    ImVec4 renamed;
    ImVec4 added;
    ImVec4 modified;
    ImVec4 diff_added_text;
    ImVec4 diff_removed_text;
    ImVec4 diff_hunk_text;
    ImVec4 error_text;
    ImU32 diff_added_background = 0;
    ImU32 diff_removed_background = 0;
    ImU32 graph[GRAPH_COLOR_COUNT] = {}; // the history graph's lines, by GraphRow colour
};

// The theme's name for people, e.g. "Graphite".
const char* theme_name(Theme theme);

// The theme's name in the settings file, e.g. "graphite".
const char* theme_key(Theme theme);

// The theme with this settings key. Returns false (and leaves theme alone) for an unknown one.
bool theme_from_key(const std::string& key, Theme& theme);

// Set Dear ImGui's style for the theme at this monitor scale, and the theme's own colours.
void theme_apply(Theme theme, float dpi_scale);

// The current theme and its own colours.
Theme theme_current();
const ThemeColors& theme_colors();

// Draw the theme's pattern into the rectangle (screen pixels), anchored to its corner.
void theme_draw_pattern(ImDrawList* draw, ImVec2 min, ImVec2 max, float dpi_scale);
