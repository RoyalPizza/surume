#include "gui.hpp"

#include "git.hpp" // git_pick_remote only; the GUI never runs git
#include "log.hpp"
#include "theme.hpp"
#include "imgui.h"
#include "imgui_internal.h" // ImGuiItemFlags_MixedValue

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Layout
constexpr float HEADER_HEIGHT = 40.0f;
constexpr float GRAPH_LANE_WIDTH = 14.0f;    // the history graph, at 100%
constexpr float GRAPH_MAX_WIDTH = 112.0f;    // past this many lanes squeeze together
constexpr float GRAPH_LINE_THICKNESS = 2.0f;
constexpr float GRAPH_DOT_RADIUS = 4.0f;
constexpr float GRAPH_RING_THICKNESS = 2.0f; // a merge's dot is a ring
constexpr float HEADER_PADDING_X = 8.0f;
constexpr float HEADER_BUTTON_SPACING = 4.0f;
constexpr float SYNC_BUTTON_EXTRA_WIDTH = 16.0f;
constexpr float REPO_PICKER_MIN_WIDTH = 260.0f;
constexpr float DROPDOWN_ARROW_SCALE = 0.6f; // of the font size
constexpr float SPLITTER_WIDTH = 4.0f;
constexpr float MIN_COLUMN_WIDTH = 160.0f;
constexpr float MAX_COLUMN_WIDTH = 600.0f;
constexpr float COMMIT_FOOTER_HEIGHT = 184.0f; // with its padding
constexpr float PANEL_PADDING_X = 8.0f; // inside the file list, history list and commit footer
constexpr float PANEL_PADDING_Y = 6.0f;
constexpr float COMMIT_DESCRIPTION_HEIGHT = 52.0f;
constexpr float EMPTY_STATE_BUTTON_WIDTH = 200.0f;
constexpr float EMPTY_HINT_Y_FRACTION = 0.45f;
constexpr float STATUS_MESSAGE_MARGIN_X = 8.0f;
constexpr float STATUS_MESSAGE_MARGIN_BOTTOM = 4.0f;
constexpr float STATUS_DETAILS_HEIGHT = 140.0f; // Git's output under an error
constexpr float COMMIT_INFO_FRACTION = 0.35f; // share of the History pane for commit info
constexpr size_t LARGE_DIFF_BYTES = 4 * 1024 * 1024; // placeholder above this
constexpr float BYTES_PER_MEGABYTE = 1024.0f * 1024.0f;
constexpr float DIFF_BACKGROUND_OVERSCAN = 8000.0f; // reaches past horizontal scroll
constexpr float LINE_PICK_INSET = 0.15f;    // gutter checkbox: margin, of the row height
constexpr float LINE_PICK_ROUNDING = 0.5f;  // of the theme's frame rounding
constexpr float LINE_PICK_MARK_PAD = 0.15f; // check mark inside the box
constexpr float LINE_PICK_MIXED_PAD = 0.3f; // mixed-state square inside the box

// Title row
constexpr float TITLE_EXTRA_PADDING_Y = 3.0f; // above and below the menus, so the row is as
                                              // tall as Windows' own title bar
constexpr float TITLE_ICON_FRACTION = 0.7f;   // the app icon's size, of the row's height
constexpr float WINDOW_BUTTON_WIDTH = 46.0f;  // like Windows' caption buttons
constexpr float WINDOW_GLYPH_SIZE = 10.0f;    // the window buttons' glyphs
constexpr float WINDOW_RESTORE_SHIFT = 0.4f;  // restore glyph: offset of the back square, of half
constexpr ImU32 CLOSE_BUTTON_HOVER = IM_COL32(0xC4, 0x2B, 0x1C, 255); // Windows' own red

// Modals
constexpr float DIALOG_BUTTON_WIDTH = 100.0f;
constexpr float ABOUT_WIDTH = 320.0f;
constexpr float ABOUT_BUTTON_WIDTH = 80.0f;
constexpr float SETTINGS_WIDTH = 560.0f;
constexpr float AUTO_FETCH_INPUT_WIDTH = 60.0f;
constexpr float THEME_COMBO_WIDTH = 120.0f;
constexpr int AUTO_FETCH_STEP = 1;
constexpr int AUTO_FETCH_FAST_STEP = 5;
constexpr float BRANCH_MODAL_WIDTH = 420.0f;
constexpr float CREATE_BRANCH_BUTTON_WIDTH = 150.0f;
constexpr float DELETE_LIST_HEIGHT = 120.0f;
constexpr float DELETE_LIST_MAX_HEIGHT = 150.0f;
constexpr float CLONE_MODAL_WIDTH = 520.0f;
constexpr float BROWSE_BUTTON_WIDTH = 90.0f;

// Text buffers
constexpr int PICKER_LABEL_SIZE = 160;
constexpr int COMMIT_LABEL_SIZE = 128;
constexpr int BRANCH_NAME_SIZE = 128;
constexpr int SETTINGS_PATH_SIZE = 512;

// UTF-8 arrows (Segoe UI has them)
constexpr const char* ARROW_UP = "\xE2\x86\x91";
constexpr const char* ARROW_DOWN = "\xE2\x86\x93";

constexpr ImGuiWindowFlags MAIN_WINDOW_FLAGS =
    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoBringToFrontOnFocus;

// Single GUI instance: widget text and selections that live across frames
static float ui_scale = 1.0f; // DPI scale for this frame, from the style
static char new_branch_name[BRANCH_NAME_SIZE] = {};
static std::string delete_branch_name; // selected in Delete Branch; empty: none
static char settings_git_path[SETTINGS_PATH_SIZE] = {};
static char settings_open_directory[SETTINGS_PATH_SIZE] = {};
static char settings_editor_path[SETTINGS_PATH_SIZE] = {};
static bool settings_is_discard_confirmed = true;
static bool settings_is_stash_drop_confirmed = true;
static bool settings_is_auto_fetch_enabled = false;
static int settings_auto_fetch_minutes = 15;
static int settings_theme = 0; // a Theme
static bool is_settings_loaded = false;
static std::string pending_discard_path; // empty means every change
static bool is_discard_modal_requested = false;
static BranchInfo pending_checkout;         // branch to switch to after the stash prompt
static bool is_switch_modal_requested = false;
static bool is_publish_remote_popup_requested = false;
static bool is_status_details_open = false;
static int frame_ticked_count = 0;     // see count_files
static int frame_conflicted_count = 0;
static char clone_url[SETTINGS_PATH_SIZE] = {};
static char clone_folder[SETTINGS_PATH_SIZE] = {}; // the folder the clone goes into
static char clone_name[BRANCH_NAME_SIZE] = {};     // the new folder's name, from the URL
static bool is_clone_name_edited = false;
static bool is_drop_stash_modal_requested = false;
static NavMode shown_nav_mode = NavMode::CHANGES;
static bool should_scroll_to_selection = false; // set by arrow keys; the row scrolls into view
static std::vector<int> visible_files;          // filtered file indices, rebuilt every frame
static bool is_first_frame = true;
static int last_frame_popup_count = 0; // popups open at the end of the last frame

// Pixel sizes above are for 96 DPI; scale them for the current monitor.
static float scaled(float pixels)
{
    return pixels * ui_scale;
}

// Opening repositories needs git. Allowed until the startup check says it's missing.
static bool can_open_repos(const AppState& state)
{
    return state.is_git_found || !state.is_git_checked;
}

static void request(AppState& state, RequestKind kind)
{
    Request request;
    request.kind = kind;
    state.requests.push_back(request);
}

static void request_text(AppState& state, RequestKind kind, const std::string& text)
{
    Request request;
    request.kind = kind;
    request.text = text;
    state.requests.push_back(request);
}

// What the sync button (and the Fetch, Pull and Push menu items) would do now.
enum class SyncAction
{
    NONE,          // disabled; reason says why
    FETCH,
    PULL,
    PUSH,
    PUBLISH,
    CHOOSE_REMOTE, // publish, but several remotes and no origin: ask which one
};

struct SyncPlan
{
    SyncAction action = SyncAction::NONE;
    std::string remote;
    std::string upstream_branch; // without the remote
    std::string label;
    const char* reason = ""; // tooltip when disabled
};

// A modal, menu or popup is open: keys belong to it, not to the lists and shortcuts behind.
static bool is_any_popup_open()
{
    return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

// Counted once per frame (count_files): with thousands of changed files, every pass over
// the list adds up, and several widgets ask.
static void count_files(const AppState& state)
{
    frame_ticked_count = 0;
    frame_conflicted_count = 0;
    for (const FileStatus& file : state.repo.files)
    {
        frame_ticked_count += state.unticked_paths.count(file.path) == 0 ? 1 : 0;
        frame_conflicted_count += file.is_conflicted ? 1 : 0;
    }
}

static bool has_conflicts(const AppState&)
{
    return frame_conflicted_count > 0;
}

// Pull when behind (also when ahead too: the pull must come first), push when ahead, fetch
// when even, publish a branch without an upstream.
static SyncPlan plan_sync(const AppState& state)
{
    SyncPlan plan;
    const BranchStatus& head = state.repo.head;
    plan.label = "Fetch";
    if (state.active_repo.empty())
    {
        plan.reason = "No repository open.";
        return plan;
    }
    if (head.name.empty())
    {
        plan.reason = "HEAD is detached: switch to a branch to sync.";
        return plan;
    }
    if (state.repo.remotes.empty())
    {
        plan.label = "No remote";
        plan.reason = "This repository has no remote to sync with.";
        return plan;
    }

    bool has_remote = git_pick_remote(state.repo, plan.remote, plan.upstream_branch);
    if (head.upstream.empty())
    {
        plan.label = "Publish branch";
        plan.action = has_remote ? SyncAction::PUBLISH : SyncAction::CHOOSE_REMOTE;
        plan.upstream_branch = head.name;
        return plan;
    }
    if (!has_remote)
    {
        plan.reason = "The upstream branch's remote no longer exists.";
        return plan;
    }

    char label[PICKER_LABEL_SIZE];
    if (head.behind > 0)
    {
        snprintf(label, sizeof(label), "Pull %s  %s%d", plan.remote.c_str(), ARROW_DOWN,
            head.behind);
        plan.label = label;
        if (has_conflicts(state))
        {
            plan.reason = "Finish the merge (resolve the conflicts) before pulling.";
            return plan;
        }
        plan.action = SyncAction::PULL;
    }
    else if (head.ahead > 0)
    {
        snprintf(label, sizeof(label), "Push %s  %s%d", plan.remote.c_str(), ARROW_UP,
            head.ahead);
        plan.label = label;
        plan.action = SyncAction::PUSH;
    }
    else
    {
        plan.label = "Fetch " + plan.remote;
        plan.action = SyncAction::FETCH;
    }
    return plan;
}

static void request_sync(AppState& state, RequestKind kind, const SyncPlan& plan)
{
    Request request;
    request.kind = kind;
    request.text = plan.remote;
    request.text2 = plan.upstream_branch;
    state.requests.push_back(request);
}

// Do what the plan says. CHOOSE_REMOTE opens the remote picker.
static void run_sync(AppState& state, const SyncPlan& plan)
{
    if (state.is_mutation_running)
    {
        return;
    }

    switch (plan.action)
    {
        case SyncAction::NONE:
            return;
        case SyncAction::FETCH:
            request_sync(state, RequestKind::FETCH, plan);
            return;
        case SyncAction::PULL:
            request_sync(state, RequestKind::PULL, plan);
            return;
        case SyncAction::PUSH:
            request_sync(state, RequestKind::PUSH, plan);
            return;
        case SyncAction::PUBLISH:
            request_sync(state, RequestKind::PUBLISH, plan);
            return;
        case SyncAction::CHOOSE_REMOTE:
            is_publish_remote_popup_requested = true;
            return;
    }
}

// Push to the upstream, or publish a branch that has none.
static void push_or_publish(AppState& state, const SyncPlan& plan)
{
    if (plan.action == SyncAction::PUBLISH || plan.action == SyncAction::CHOOSE_REMOTE)
    {
        run_sync(state, plan);
    }
    else if (!state.repo.head.upstream.empty() && !plan.remote.empty() &&
        !state.is_mutation_running)
    {
        request_sync(state, RequestKind::PUSH, plan);
    }
}

// Discard path, or every change when path is empty: after a confirmation unless Settings
// turned it off.
static void request_discard(AppState& state, const std::string& path)
{
    if (!state.settings.is_discard_confirmed)
    {
        request_text(state, RequestKind::DISCARD, path);
        return;
    }
    pending_discard_path = path;
    is_discard_modal_requested = true;
}

// -------------------------------------------------------------------------
// Modals
// -------------------------------------------------------------------------

// Dimmed text that wraps at the window's edge (dialogs have a fixed width).
static void wrapped_hint(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// Escape closes the current dialog, even while one of its text fields has the keyboard (the
// field takes the key to drop its focus, so ask for it whoever owns it). Not when a combo
// inside the dialog was open: Escape closed that (before this frame's drawing) instead.
static bool is_escape_pressed()
{
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    bool was_innermost = g.BeginPopupStack.Size >= last_frame_popup_count;
    return was_innermost &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, ImGuiKeyOwner_Any);
}

static void render_about_modal()
{
    ImGui::SetNextWindowSize(ImVec2(scaled(ABOUT_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("About Surume", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    ImGui::Text("Surume");
    ImGui::TextDisabled("v0.1.0");
    ImGui::Spacing();
    ImGui::TextWrapped("A native C++ desktop Git client built with Dear ImGui.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - scaled(ABOUT_BUTTON_WIDTH)) * 0.5f);
    if (ImGui::Button("OK", ImVec2(scaled(ABOUT_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

static void load_settings_fields(const AppSettings& settings)
{
    strncpy_s(settings_git_path, settings.git_path.c_str(), sizeof(settings_git_path) - 1);
    strncpy_s(settings_open_directory, settings.default_open_directory.c_str(),
        sizeof(settings_open_directory) - 1);
    strncpy_s(settings_editor_path, settings.editor_path.c_str(),
        sizeof(settings_editor_path) - 1);
    settings_is_discard_confirmed = settings.is_discard_confirmed;
    settings_is_stash_drop_confirmed = settings.is_stash_drop_confirmed;
    settings_is_auto_fetch_enabled = settings.is_auto_fetch_enabled;
    settings_auto_fetch_minutes = settings.auto_fetch_interval_minutes;
    Theme theme = DEFAULT_THEME;
    theme_from_key(settings.theme, theme);
    settings_theme = (int)theme;
    is_settings_loaded = true;
}

static void render_settings_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(SETTINGS_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    if (!is_settings_loaded)
    {
        load_settings_fields(state.settings);
    }

    // The widest label decides where the fields start (it depends on the theme's font).
    // label_width counts from the window's edge, as SameLine does.
    const ImGuiStyle& style = ImGui::GetStyle();
    float label_width = style.WindowPadding.x + ImGui::CalcTextSize("Default open directory").x +
        style.ItemSpacing.x * 2.0f;
    float input_width = ImGui::GetContentRegionAvail().x - (label_width - style.WindowPadding.x);

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Git executable path");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(input_width);
    ImGui::InputTextWithHint("##gitpath", "Leave empty to use PATH",
        settings_git_path, sizeof(settings_git_path));

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Default open directory");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(input_width);
    ImGui::InputTextWithHint("##opendir", "Leave empty for last used",
        settings_open_directory, sizeof(settings_open_directory));

    ImGui::AlignTextToFramePadding();
    ImGui::Text("External editor");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(input_width);
    ImGui::InputTextWithHint("##editor", "Editor's exe; empty: each file's default app",
        settings_editor_path, sizeof(settings_editor_path));

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Theme");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(scaled(THEME_COMBO_WIDTH));
    const char* theme_names[THEME_COUNT];
    for (int i = 0; i < THEME_COUNT; i++)
    {
        theme_names[i] = theme_name((Theme)i);
    }
    ImGui::Combo("##theme", &settings_theme, theme_names, THEME_COUNT);

    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Auto-fetch");
    ImGui::SameLine(label_width);
    ImGui::Checkbox("##autofetch", &settings_is_auto_fetch_enabled);
    if (settings_is_auto_fetch_enabled)
    {
        ImGui::SameLine();
        ImGui::Text("every");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(scaled(AUTO_FETCH_INPUT_WIDTH));
        ImGui::InputInt("##autofetchminutes", &settings_auto_fetch_minutes,
            AUTO_FETCH_STEP, AUTO_FETCH_FAST_STEP);
        settings_auto_fetch_minutes = std::clamp(settings_auto_fetch_minutes,
            AUTO_FETCH_MIN_MINUTES, AUTO_FETCH_MAX_MINUTES);
        ImGui::SameLine();
        ImGui::Text("min");
    }

    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Confirm before");
    ImGui::SameLine(label_width);
    ImGui::Checkbox("discarding changes", &settings_is_discard_confirmed);
    ImGui::SetCursorPosX(label_width);
    ImGui::Checkbox("discarding a stash", &settings_is_stash_drop_confirmed);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button("Save", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        LOG_INFO("Settings: saved");
        state.settings.editor_path = settings_editor_path;
        state.settings.is_discard_confirmed = settings_is_discard_confirmed;
        state.settings.is_stash_drop_confirmed = settings_is_stash_drop_confirmed;
        state.settings.git_path = settings_git_path;
        state.settings.default_open_directory = settings_open_directory;
        state.settings.is_auto_fetch_enabled = settings_is_auto_fetch_enabled;
        state.settings.auto_fetch_interval_minutes = settings_auto_fetch_minutes;
        state.settings.theme = theme_key((Theme)settings_theme);
        request(state, RequestKind::SAVE_SETTINGS);
        is_settings_loaded = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        is_settings_loaded = false;
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// The repository's name from its URL: the last path part without ".git"
// ("https://host/user/surume.git" and "git@host:user/surume" give "surume").
static std::string name_from_url(const std::string& url)
{
    std::string name = url;
    while (!name.empty() && (name.back() == '/' || name.back() == '\\'))
    {
        name.pop_back();
    }
    size_t cut = name.find_last_of("/\\:");
    if (cut != std::string::npos)
    {
        name = name.substr(cut + 1);
    }
    constexpr const char* GIT_SUFFIX = ".git";
    size_t suffix_length = strlen(GIT_SUFFIX);
    if (name.size() > suffix_length &&
        name.compare(name.size() - suffix_length, suffix_length, GIT_SUFFIX) == 0)
    {
        name.resize(name.size() - suffix_length);
    }
    return name;
}

static void render_clone_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(CLONE_MODAL_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Clone Repository", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    if (!state.picked_clone_folder.empty())
    {
        strncpy_s(clone_folder, state.picked_clone_folder.c_str(), sizeof(clone_folder) - 1);
        state.picked_clone_folder.clear();
    }

    // The widest label decides where the fields start (it depends on the theme's font).
    // label_width counts from the window's edge, as SameLine does.
    const ImGuiStyle& style = ImGui::GetStyle();
    float label_width = style.WindowPadding.x + ImGui::CalcTextSize("Into folder").x +
        style.ItemSpacing.x * 2.0f;
    float input_width = ImGui::GetContentRegionAvail().x - (label_width - style.WindowPadding.x);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("URL");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(input_width);
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    if (ImGui::InputTextWithHint("##cloneurl", "https://github.com/user/repo.git", clone_url,
        sizeof(clone_url)) && !is_clone_name_edited)
    {
        strncpy_s(clone_name, name_from_url(clone_url).c_str(), sizeof(clone_name) - 1);
    }

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Into folder");
    ImGui::SameLine(label_width);
    float browse_width = scaled(BROWSE_BUTTON_WIDTH);
    ImGui::SetNextItemWidth(input_width - browse_width - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##clonefolder", "Folder that will hold the repository",
        clone_folder, sizeof(clone_folder));
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(browse_width, 0)))
    {
        request_text(state, RequestKind::PICK_CLONE_FOLDER, clone_folder);
    }

    ImGui::AlignTextToFramePadding();
    ImGui::Text("Name");
    ImGui::SameLine(label_width);
    ImGui::SetNextItemWidth(input_width);
    if (ImGui::InputText("##clonename", clone_name, sizeof(clone_name)))
    {
        is_clone_name_edited = clone_name[0] != '\0';
    }

    std::string destination = std::string(clone_folder) + "\\" + clone_name;
    bool is_valid = clone_url[0] != '\0' && clone_folder[0] != '\0' && clone_name[0] != '\0';
    ImGui::Spacing();
    if (is_valid)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("Creates %s", destination.c_str()); // long paths wrap
        ImGui::PopStyleColor();
    }
    else
    {
        ImGui::TextDisabled("Enter a URL and a folder.");
    }
    ImGui::Separator();

    ImGui::BeginDisabled(!is_valid || state.is_network_running);
    if (ImGui::Button("Clone", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        Request clone;
        clone.kind = RequestKind::CLONE;
        clone.text = clone_url;
        clone.text2 = destination;
        state.requests.push_back(clone);
        clone_url[0] = '\0';
        clone_name[0] = '\0';
        is_clone_name_edited = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void create_branch(AppState& state)
{
    LOG_INFO("NewBranchModal: creating branch '%s'", new_branch_name);
    request_text(state, RequestKind::CREATE_BRANCH, new_branch_name);
}

static void render_new_branch_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(BRANCH_MODAL_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("New Branch", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    const char* source = state.repo.head.name.empty() ? "(detached HEAD)" :
        state.repo.head.name.c_str();
    ImGui::Text("Create from: %s", source);
    ImGui::Spacing();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere(); // type the name straight away
    }
    bool is_enter_pressed = ImGui::InputTextWithHint("##newbranch", "Branch name",
        new_branch_name, sizeof(new_branch_name), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::Spacing();

    bool is_valid = new_branch_name[0] != '\0';
    ImGui::BeginDisabled(!is_valid);
    ImVec2 create_size = ImVec2(scaled(CREATE_BRANCH_BUTTON_WIDTH), 0);
    bool is_create_clicked = ImGui::Button("Create Branch", create_size);
    ImGui::EndDisabled();

    if (is_valid && (is_create_clicked || is_enter_pressed))
    {
        create_branch(state);
        new_branch_name[0] = '\0';
        ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        new_branch_name[0] = '\0';
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// Select name in the Delete Branch list.
static void preselect_branch_to_delete(const std::string& name)
{
    delete_branch_name = name;
}

static void delete_branch(AppState& state, const std::string& name)
{
    LOG_INFO("DeleteBranchModal: deleting '%s'", name.c_str());
    request_text(state, RequestKind::DELETE_BRANCH, name);
}

static void render_delete_branch_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(BRANCH_MODAL_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Delete Branch", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    // Local branches other than the current one
    std::vector<const BranchInfo*> deletable;
    for (const BranchInfo& branch : state.repo.branches)
    {
        if (!branch.is_current && branch.location != BranchLocation::REMOTE)
        {
            deletable.push_back(&branch);
        }
    }

    ImGui::Text("Select a local branch to delete:");
    ImGui::Spacing();

    if (deletable.empty())
    {
        ImGui::TextDisabled("No other local branches.");
    }
    else
    {
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
            ImVec2(FLT_MAX, scaled(DELETE_LIST_MAX_HEIGHT)));
        if (ImGui::BeginChild("##deletelist", ImVec2(0, scaled(DELETE_LIST_HEIGHT)), true))
        {
            for (int i = 0; i < (int)deletable.size(); ++i)
            {
                const std::string& name = deletable[i]->name;
                if (ImGui::Selectable(name.c_str(), delete_branch_name == name))
                {
                    delete_branch_name = name;
                }
            }
        }
        ImGui::EndChild();
    }

    ImGui::Spacing();
    wrapped_hint("Safe delete only — fails if branch has unmerged commits.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // By name: the list can change under the modal when a refresh lands
    bool is_valid = false;
    for (const BranchInfo* branch : deletable)
    {
        is_valid = is_valid || branch->name == delete_branch_name;
    }
    ImGui::BeginDisabled(!is_valid);
    if (ImGui::Button("Delete", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        delete_branch(state, delete_branch_name);
        delete_branch_name.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        delete_branch_name.clear();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

static void render_discard_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(BRANCH_MODAL_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Discard Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    if (pending_discard_path.empty())
    {
        ImGui::TextWrapped("Discard all %d changed files?", (int)state.repo.files.size());
    }
    else
    {
        ImGui::TextWrapped("Discard changes to %s?", pending_discard_path.c_str());
    }
    wrapped_hint("New files are deleted. This can't be undone.");
    ImGui::Spacing();

    if (ImGui::Button("Discard", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        request_text(state, RequestKind::DISCARD, pending_discard_path);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void request_checkout(AppState& state, const BranchInfo& branch, RequestKind kind)
{
    Request checkout;
    checkout.kind = kind;
    checkout.text = branch.name;
    checkout.flag = branch.location == BranchLocation::REMOTE;
    state.requests.push_back(checkout);
}

// Switching branches with uncommitted changes: stash them first, or let git try anyway.
static void render_switch_modal(AppState& state)
{
    ImGui::SetNextWindowSize(ImVec2(scaled(BRANCH_MODAL_WIDTH), 0), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Switch Branch", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }

    bool is_one = state.repo.files.size() == 1;
    ImGui::TextWrapped("You have %d uncommitted change%s. Stash %s before switching to %s?",
        (int)state.repo.files.size(), is_one ? "" : "s", is_one ? "it" : "them",
        pending_checkout.name.c_str());
    wrapped_hint(is_one ? "Switching anyway carries it over, or fails if it conflicts." :
        "Switching anyway carries them over, or fails if they conflict.");
    ImGui::Spacing();
    ImVec2 width = ImVec2(0, 0); // fit the label
    if (ImGui::Button("Stash and switch", width))
    {
        request_checkout(state, pending_checkout, RequestKind::STASH_AND_CHECKOUT);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Switch anyway", width))
    {
        request_checkout(state, pending_checkout, RequestKind::CHECKOUT_BRANCH);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void render_drop_stash_modal(AppState& state)
{
    if (!ImGui::BeginPopupModal("Discard Stash", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        return;
    }
    ImGui::TextUnformatted("Discard the stashed changes? This can't be undone.");
    ImGui::Spacing();
    if (ImGui::Button("Discard", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        request_text(state, RequestKind::STASH_DROP, state.selected_stash_ref);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)) ||
        is_escape_pressed())
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Open any modals the GUI requested last frame. Must run before the modals are drawn.
static void open_requested_modals(AppState& state)
{
    if (is_switch_modal_requested)
    {
        ImGui::OpenPopup("Switch Branch");
        is_switch_modal_requested = false;
    }
    if (is_drop_stash_modal_requested)
    {
        ImGui::OpenPopup("Discard Stash");
        is_drop_stash_modal_requested = false;
    }
    if (is_discard_modal_requested)
    {
        ImGui::OpenPopup("Discard Changes");
        is_discard_modal_requested = false;
    }
    if (state.is_about_modal_requested)
    {
        ImGui::OpenPopup("About Surume");
        state.is_about_modal_requested = false;
    }
    if (state.is_settings_modal_requested)
    {
        ImGui::OpenPopup("Settings");
        state.is_settings_modal_requested = false;
    }
    if (state.is_clone_modal_requested)
    {
        ImGui::OpenPopup("Clone Repository");
        state.is_clone_modal_requested = false;
        if (clone_folder[0] == '\0')
        {
            strncpy_s(clone_folder, state.settings.default_open_directory.c_str(),
                sizeof(clone_folder) - 1);
        }
    }
    if (state.is_new_branch_modal_requested)
    {
        ImGui::OpenPopup("New Branch");
        state.is_new_branch_modal_requested = false;
    }
    if (state.is_delete_branch_modal_requested)
    {
        ImGui::OpenPopup("Delete Branch");
        state.is_delete_branch_modal_requested = false;
    }
}

// -------------------------------------------------------------------------
// Menu bar
// -------------------------------------------------------------------------

static void render_file_menu(AppState& state)
{
    if (!ImGui::BeginMenu("File"))
    {
        return;
    }

    if (ImGui::MenuItem("Open Repository...", "Ctrl+O", false, can_open_repos(state)))
    {
        request(state, RequestKind::OPEN_REPO_DIALOG);
    }
    if (ImGui::MenuItem("Clone Repository...", "Ctrl+Shift+O", false, can_open_repos(state)))
    {
        state.is_clone_modal_requested = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Settings..."))
    {
        state.is_settings_modal_requested = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Exit", "Alt+F4"))
    {
        request(state, RequestKind::EXIT);
    }
    ImGui::EndMenu();
}

static void render_edit_menu()
{
    if (!ImGui::BeginMenu("Edit"))
    {
        return;
    }

    ImGui::MenuItem("Undo", "Ctrl+Z", false, false);
    ImGui::MenuItem("Redo", "Ctrl+Y", false, false);
    ImGui::Separator();
    ImGui::MenuItem("Cut", "Ctrl+X", false, false);
    ImGui::MenuItem("Copy", "Ctrl+C", false, false);
    ImGui::MenuItem("Paste", "Ctrl+V", false, false);
    ImGui::EndMenu();
}

static void render_view_menu(AppState& state)
{
    if (!ImGui::BeginMenu("View"))
    {
        return;
    }

    if (ImGui::MenuItem("Changes", "Ctrl+1", state.nav_mode == NavMode::CHANGES))
    {
        state.nav_mode = NavMode::CHANGES;
    }
    if (ImGui::MenuItem("History", "Ctrl+2", state.nav_mode == NavMode::HISTORY))
    {
        state.nav_mode = NavMode::HISTORY;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Refresh", "F5", false, !state.active_repo.empty()))
    {
        request(state, RequestKind::REFRESH);
    }
    ImGui::EndMenu();
}

// Fetch, Pull and Push, each enabled when it makes sense on its own (the sync button only
// offers the one that fits). Shortcuts as in GitHub Desktop.
static void render_sync_menu_items(AppState& state)
{
    SyncPlan plan = plan_sync(state);
    bool is_idle = !state.is_mutation_running;
    bool has_upstream = !state.repo.head.upstream.empty();
    bool can_fetch = is_idle && !plan.remote.empty();
    bool can_pull = is_idle && has_upstream && !plan.remote.empty() && !has_conflicts(state);
    bool can_push = is_idle && (plan.action == SyncAction::PUBLISH ||
        plan.action == SyncAction::CHOOSE_REMOTE || (has_upstream && !plan.remote.empty()));

    if (ImGui::MenuItem("Fetch", "Ctrl+Shift+T", false, can_fetch))
    {
        request_sync(state, RequestKind::FETCH, plan);
    }
    if (ImGui::MenuItem("Pull", "Ctrl+Shift+P", false, can_pull))
    {
        request_sync(state, RequestKind::PULL, plan);
    }
    const char* push_label = has_upstream ? "Push" : "Publish branch";
    if (ImGui::MenuItem(push_label, "Ctrl+P", false, can_push))
    {
        push_or_publish(state, plan);
    }
}

static void render_repository_menu(AppState& state)
{
    if (!ImGui::BeginMenu("Repository"))
    {
        return;
    }

    bool has_repo = !state.active_repo.empty();
    if (ImGui::MenuItem("Open in Explorer", nullptr, false, has_repo))
    {
        request(state, RequestKind::OPEN_IN_EXPLORER);
    }
    if (ImGui::MenuItem("Open in Terminal", nullptr, false, has_repo))
    {
        request(state, RequestKind::OPEN_IN_TERMINAL);
    }
    bool has_editor = !state.settings.editor_path.empty();
    if (ImGui::MenuItem("Open in Editor", "Ctrl+Shift+A", false, has_repo && has_editor))
    {
        request_text(state, RequestKind::OPEN_IN_EDITOR, "");
    }
    if (!has_editor && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Set an external editor in Settings");
    }
    ImGui::Separator();
    render_sync_menu_items(state);
    ImGui::Separator();
    bool can_discard = has_repo && !state.repo.files.empty() && !state.is_mutation_running;
    // "..." only when a confirmation follows
    const char* discard_all_label = state.settings.is_discard_confirmed ?
        "Discard all changes..." : "Discard all changes";
    if (ImGui::MenuItem(discard_all_label, nullptr, false, can_discard))
    {
        request_discard(state, "");
    }
    ImGui::EndMenu();
}

static void render_branch_menu(AppState& state)
{
    if (!ImGui::BeginMenu("Branch"))
    {
        return;
    }

    bool has_repo = !state.active_repo.empty();
    if (ImGui::MenuItem("New Branch...", "Ctrl+Shift+N", false, has_repo))
    {
        state.is_new_branch_modal_requested = true;
    }
    if (ImGui::MenuItem("Delete Branch...", nullptr, false, has_repo))
    {
        state.is_delete_branch_modal_requested = true;
    }
    ImGui::Separator();
    bool can_stash = has_repo && !state.repo.files.empty() && !state.is_mutation_running;
    if (ImGui::MenuItem("Stash all changes", nullptr, false, can_stash))
    {
        request(state, RequestKind::STASH);
    }
    ImGui::EndMenu();
}

static void render_help_menu(AppState& state)
{
    if (!ImGui::BeginMenu("Help"))
    {
        return;
    }

    if (ImGui::MenuItem("About Surume"))
    {
        state.is_about_modal_requested = true;
    }
    ImGui::EndMenu();
}

// The app icon at the left of the title row. Only drawn: the space drags the window.
static void render_title_icon(const TitleBar& title)
{
    float row = title.height;
    if (title.icon_texture != nullptr)
    {
        float size = row * TITLE_ICON_FRACTION;
        ImVec2 min = ImVec2((row - size) * 0.5f, (row - size) * 0.5f);
        ImGui::GetWindowDrawList()->AddImage((ImTextureID)title.icon_texture, min,
            ImVec2(min.x + size, min.y + size));
    }
    ImGui::SetCursorPosX(row);
}

// The theme's Japanese name, if it has one, in the middle of the title row in the accent
// colour. Only drawn, so the row still drags the window there.
static void render_title_name(const TitleBar& title)
{
    const char* name = theme_colors().title;
    if (name[0] == '\0')
    {
        return;
    }

    ImVec2 size = ImGui::CalcTextSize(name);
    float left = std::max((ImGui::GetWindowWidth() - size.x) * 0.5f, title.menus_end);
    float top = (title.height - size.y) * 0.5f;
    ImGui::GetWindowDrawList()->AddText(ImVec2(left, top), theme_colors().accent, name);
}

// Thin line glyphs like Windows' own: a dash, a square (two when maximized), an X.
static void render_window_glyph(ImDrawList* draw, WindowButton button, bool is_maximized,
    ImVec2 center, ImU32 color)
{
    float half = scaled(WINDOW_GLYPH_SIZE) * 0.5f;
    float thickness = std::max(1.0f, ui_scale);
    float x = center.x;
    float y = center.y;
    switch (button)
    {
        case WindowButton::NONE:
            return;

        case WindowButton::MINIMIZE:
            draw->AddLine(ImVec2(x - half, y), ImVec2(x + half, y), color, thickness);
            return;

        case WindowButton::MAXIMIZE:
        {
            float left = x - half;
            float top = y - half;
            float right = x + half;
            float bottom = y + half;
            if (!is_maximized)
            {
                draw->AddRect(ImVec2(left, top), ImVec2(right, bottom), color, 0.0f, 0, thickness);
                return;
            }

            // Restore: a front square, and the corner of the one behind it
            float shift = half * WINDOW_RESTORE_SHIFT;
            draw->AddRect(ImVec2(left, top + shift), ImVec2(right - shift, bottom), color, 0.0f,
                0, thickness);
            draw->AddLine(ImVec2(left + shift, top + shift), ImVec2(left + shift, top), color,
                thickness);
            draw->AddLine(ImVec2(left + shift, top), ImVec2(right, top), color, thickness);
            draw->AddLine(ImVec2(right, top), ImVec2(right, bottom - shift), color, thickness);
            draw->AddLine(ImVec2(right, bottom - shift), ImVec2(right - shift, bottom - shift),
                color, thickness);
            return;
        }

        case WindowButton::CLOSE:
            draw->AddLine(ImVec2(x - half, y - half), ImVec2(x + half, y + half), color,
                thickness);
            draw->AddLine(ImVec2(x - half, y + half), ImVec2(x + half, y - half), color,
                thickness);
            return;
    }
}

// Minimize, maximize (or restore) and close at the right end of the title row, the size of
// Windows' own. Only drawn here: main.cpp reports them to Windows as its own buttons, so they
// work behind modals and the maximize button shows Windows 11's snap layouts.
static void render_window_buttons(TitleBar& title)
{
    constexpr WindowButton BUTTONS[WINDOW_BUTTON_COUNT] = {
        WindowButton::MINIMIZE, WindowButton::MAXIMIZE, WindowButton::CLOSE };
    float width = scaled(WINDOW_BUTTON_WIDTH);
    float right = ImGui::GetWindowWidth();
    title.button_width = width;
    title.buttons_start = std::max(right - WINDOW_BUTTON_COUNT * width, title.menus_end);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(ImVec2(0, 0), ImVec2(right, title.height), false);
    ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    for (int i = 0; i < WINDOW_BUTTON_COUNT; i++)
    {
        ImVec2 min = ImVec2(title.buttons_start + (float)i * width, 0.0f);
        ImVec2 max = ImVec2(min.x + width, title.height);
        WindowButton button = BUTTONS[i];
        if (title.hovered == button)
        {
            ImU32 hover = button == WindowButton::CLOSE ? CLOSE_BUTTON_HOVER :
                theme_colors().window_button_hover;
            draw->AddRectFilled(min, max, hover);
        }
        ImVec2 center = ImVec2(std::floor((min.x + max.x) * 0.5f) + 0.5f,
            std::floor((min.y + max.y) * 0.5f) + 0.5f);
        render_window_glyph(draw, button, title.is_maximized, center, color);
    }
    draw->PopClipRect();
}

// The title row: the app icon, the menus, the theme's name and the window buttons. Taller
// than ImGui's menu bar, with the menus centred in it.
static void render_menu_bar(AppState& state)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float extra = scaled(TITLE_EXTRA_PADDING_Y);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
        ImVec2(style.FramePadding.x, style.FramePadding.y + extra));
    bool is_open = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar();
    if (!is_open)
    {
        return;
    }

    TitleBar& title = state.title_bar;
    title.height = ImGui::GetWindowHeight();
    render_title_icon(title);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + extra);
    render_file_menu(state);
    render_edit_menu();
    render_view_menu(state);
    render_repository_menu(state);
    render_branch_menu(state);
    render_help_menu(state);
    title.menus_end = ImGui::GetCursorScreenPos().x;
    render_title_name(title);
    render_window_buttons(title);
    ImGui::EndMainMenuBar();
}

// The monospace font main.cpp loads second, or nullptr if it couldn't be loaded.
static ImFont* mono_font()
{
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    return atlas->Fonts.Size > 1 ? atlas->Fonts[1] : nullptr;
}

// A commit hash in the monospace font, dimmed like the text around it.
static void render_hash(const std::string& hash)
{
    ImGui::PushFont(mono_font(), 0.0f);
    ImGui::TextDisabled("%s", hash.c_str());
    ImGui::PopFont();
}

// -------------------------------------------------------------------------
// Header bar
// -------------------------------------------------------------------------

// A button with a down arrow after its label, for the pickers. Returns true when clicked.
static bool dropdown_button(const char* label)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    float arrow = ImGui::GetFontSize() * DROPDOWN_ARROW_SCALE;
    ImVec2 text = ImGui::CalcTextSize(label, nullptr, true);
    ImVec2 size = ImVec2(text.x + style.FramePadding.x * 3.0f + arrow, 0.0f);
    ImVec2 position = ImGui::GetCursorScreenPos();
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
    bool is_clicked = ImGui::Button(label, size);
    ImGui::PopStyleVar();

    float height = ImGui::GetItemRectSize().y;
    ImVec2 arrow_position = ImVec2(position.x + size.x - style.FramePadding.x - arrow,
        position.y + (height - arrow) * 0.5f);
    ImGui::RenderArrow(ImGui::GetWindowDrawList(), arrow_position,
        ImGui::GetColorU32(ImGuiCol_Text), ImGuiDir_Down, DROPDOWN_ARROW_SCALE);
    return is_clicked;
}

static std::string folder_name(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    return slash != std::string::npos ? path.substr(slash + 1) : path;
}

// One recent repository in the picker: click to switch, x (or right-click) to remove it from
// the list. A repository with a problem (folder gone, no longer a repository) is marked.
static void render_recent_repo(AppState& state, int index)
{
    const std::string& repo = state.recent_repos[index];
    const char* problem = index < (int)state.recent_repo_problems.size() ?
        state.recent_repo_problems[index].c_str() : "";
    bool has_problem = problem[0] != '\0';
    bool is_active = repo == state.active_repo;
    ImGui::PushID(repo.c_str());

    char label[PICKER_LABEL_SIZE];
    snprintf(label, sizeof(label), "%s%s", folder_name(repo).c_str(),
        has_problem ? "  (unavailable)" : "");
    if (has_problem)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().error_text);
    }
    // Exactly the SmallButton plus the gap before it; any less and the auto-sizing popup
    // grows by the difference every frame.
    const ImGuiStyle& style = ImGui::GetStyle();
    float remove_width = ImGui::CalcTextSize("x").x + style.FramePadding.x * 2.0f +
        style.ItemSpacing.x;
    bool is_clicked = ImGui::Selectable(label, is_active, ImGuiSelectableFlags_AllowOverlap,
        ImVec2(ImGui::GetContentRegionAvail().x - remove_width, 0));
    if (has_problem)
    {
        ImGui::PopStyleColor();
    }
    if (is_clicked && !is_active)
    {
        request_text(state, RequestKind::SWITCH_REPO, repo);
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsItemHovered())
    {
        if (has_problem)
        {
            ImGui::SetTooltip("%s\n%s", repo.c_str(), problem);
        }
        else
        {
            ImGui::SetTooltip("%s", repo.c_str());
        }
    }

    bool is_remove_requested = false;
    if (ImGui::BeginPopupContextItem("##recentmenu"))
    {
        is_remove_requested = ImGui::MenuItem("Remove from list", nullptr, false, !is_active);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(is_active);
    is_remove_requested = ImGui::SmallButton("x") || is_remove_requested;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip(is_active ? "The open repository stays in the list" :
            "Remove from list");
    }
    ImGui::EndDisabled();
    if (is_remove_requested)
    {
        request_text(state, RequestKind::REMOVE_RECENT_REPO, repo);
    }
    ImGui::PopID();
}

static void render_repo_picker(AppState& state)
{
    const char* name = state.active_repo_name.empty() ? "No Repository" :
        state.active_repo_name.c_str();
    char label[PICKER_LABEL_SIZE];
    snprintf(label, sizeof(label), "%s##repobutton", name);
    if (dropdown_button(label))
    {
        ImGui::OpenPopup("RepoPicker");
    }

    ImGui::SetNextWindowSizeConstraints(ImVec2(scaled(REPO_PICKER_MIN_WIDTH), 0),
        ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup("RepoPicker"))
    {
        return;
    }

    ImGui::TextDisabled("Recent Repositories");
    ImGui::Separator();
    ImGui::BeginDisabled(!can_open_repos(state));
    if (state.recent_repos.empty())
    {
        ImGui::TextDisabled("No recent repositories");
    }
    else
    {
        for (int i = 0; i < (int)state.recent_repos.size(); ++i)
        {
            render_recent_repo(state, i);
        }
        ImGui::Separator();
    }

    if (ImGui::Selectable("  Open..."))
    {
        request(state, RequestKind::OPEN_REPO_DIALOG);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

// Dimmed text after a branch name saying where it lives.
static const char* branch_marker(const BranchInfo& branch)
{
    switch (branch.location)
    {
        case BranchLocation::LOCAL:
            return "local only";
        case BranchLocation::REMOTE:
            return "remote";
        case BranchLocation::LOCAL_AND_REMOTE:
            return branch.upstream.c_str();
    }
    return "";
}

static void checkout_branch(AppState& state, const BranchInfo& branch)
{
    if (!state.repo.files.empty())
    {
        pending_checkout = branch;
        is_switch_modal_requested = true;
        return;
    }
    LOG_INFO("BranchPicker: checking out '%s'", branch.name.c_str());
    Request checkout;
    checkout.kind = RequestKind::CHECKOUT_BRANCH;
    checkout.text = branch.name;
    checkout.flag = branch.location == BranchLocation::REMOTE;
    state.requests.push_back(checkout);
}

// Right-click on a branch in the picker: switch, delete (local branches but the current one),
// copy the name.
static void render_branch_context_menu(AppState& state, const BranchInfo& branch)
{
    if (!ImGui::BeginPopupContextItem("##branchmenu"))
    {
        return;
    }

    if (ImGui::MenuItem("Switch to branch", nullptr, false, !branch.is_current))
    {
        checkout_branch(state, branch);
    }
    bool can_delete = !branch.is_current && branch.location != BranchLocation::REMOTE;
    if (ImGui::MenuItem("Delete branch...", nullptr, false, can_delete))
    {
        preselect_branch_to_delete(branch.name);
        state.is_delete_branch_modal_requested = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Copy branch name"))
    {
        ImGui::SetClipboardText(branch.name.c_str());
    }
    ImGui::EndPopup();
}

static void render_branch_picker_popup(AppState& state)
{
    ImGui::TextDisabled("Switch Branch");
    ImGui::Separator();

    const std::vector<BranchInfo>& branches = state.repo.branches;
    if (ImGui::BeginTable("##branches", 2, ImGuiTableFlags_SizingFixedFit))
    {
        for (int i = 0; i < (int)branches.size(); ++i)
        {
            const BranchInfo& branch = branches[i];
            ImGui::PushID(branch.name.c_str()); // a menu stays on its branch across refreshes
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char entry[PICKER_LABEL_SIZE];
            snprintf(entry, sizeof(entry), "%s%s", branch.is_current ? "* " : "  ",
                branch.name.c_str());
            if (ImGui::Selectable(entry, branch.is_current,
                ImGuiSelectableFlags_SpanAllColumns) && !branch.is_current)
            {
                checkout_branch(state, branch);
                ImGui::CloseCurrentPopup();
            }
            render_branch_context_menu(state, branch);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", branch_marker(branch));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (!branches.empty())
    {
        ImGui::Separator();
    }
    if (ImGui::Selectable("  New Branch..."))
    {
        state.is_new_branch_modal_requested = true;
        ImGui::CloseCurrentPopup();
    }
}

static void render_branch_picker(AppState& state)
{
    // No switching while another change to the repository is still running
    bool has_repo = !state.active_repo.empty();
    ImGui::BeginDisabled(!has_repo || state.is_mutation_running);

    const std::string& current = state.repo.head.name;
    const char* name = current.empty() ? "No Branch" : current.c_str();
    char label[PICKER_LABEL_SIZE];
    snprintf(label, sizeof(label), "%s##branchbutton", name);
    if (dropdown_button(label))
    {
        ImGui::OpenPopup("BranchPicker");
    }

    if (ImGui::BeginPopup("BranchPicker"))
    {
        render_branch_picker_popup(state);
        ImGui::EndPopup();
    }

    ImGui::EndDisabled();
}

// Pick the remote to publish to, when the branch has no upstream, there is no origin and
// there are several remotes: never guess.
static void render_publish_remote_popup(AppState& state)
{
    if (is_publish_remote_popup_requested)
    {
        ImGui::OpenPopup("PublishRemote");
        is_publish_remote_popup_requested = false;
    }
    if (!ImGui::BeginPopup("PublishRemote"))
    {
        return;
    }

    ImGui::TextDisabled("Publish %s to:", state.repo.head.name.c_str());
    ImGui::Separator();
    for (const std::string& remote : state.repo.remotes)
    {
        if (ImGui::Selectable(remote.c_str()) && !state.is_mutation_running)
        {
            SyncPlan plan;
            plan.remote = remote;
            plan.upstream_branch = state.repo.head.name;
            request_sync(state, RequestKind::PUBLISH, plan);
        }
    }
    ImGui::EndPopup();
}

// One button that does what fits the branch (see plan_sync), and Cancel while a network
// command runs. What the worker is doing shows to its left.
static void render_sync_button(AppState& state, float padding_y)
{
    SyncPlan plan = plan_sync(state);
    const char* label = state.is_network_running ? "Cancel" : plan.label.c_str();
    float width = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2 +
        scaled(SYNC_BUTTON_EXTRA_WIDTH);
    float x = ImGui::GetWindowWidth() - width - scaled(HEADER_PADDING_X);

    if (state.is_busy && !state.busy_label.empty())
    {
        char busy[PICKER_LABEL_SIZE];
        snprintf(busy, sizeof(busy), "%s...", state.busy_label.c_str());
        float busy_width = ImGui::CalcTextSize(busy).x;
        ImGui::SetCursorPos(ImVec2(x - busy_width - scaled(HEADER_PADDING_X),
            padding_y + ImGui::GetStyle().FramePadding.y));
        ImGui::TextDisabled("%s", busy);
    }

    ImGui::SetCursorPos(ImVec2(x, padding_y));
    if (state.is_network_running)
    {
        if (ImGui::Button("Cancel", ImVec2(width, 0)))
        {
            request(state, RequestKind::CANCEL_SYNC);
        }
        return;
    }

    bool is_disabled = plan.action == SyncAction::NONE || state.is_mutation_running;
    ImGui::BeginDisabled(is_disabled);
    if (ImGui::Button(label, ImVec2(width, 0)))
    {
        run_sync(state, plan);
    }
    ImGui::EndDisabled();
    if (plan.reason[0] != '\0' &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", plan.reason);
    }
    render_publish_remote_popup(state);
}

// "up 2 down 1" arrows next to the branch picker, or a note when the branch isn't published.
static void render_ahead_behind(const AppState& state)
{
    const BranchStatus& head = state.repo.head;
    if (state.active_repo.empty() || head.name.empty())
    {
        return;
    }

    ImGui::SameLine(0, scaled(HEADER_BUTTON_SPACING) * 2);
    ImGui::AlignTextToFramePadding();
    if (head.upstream.empty())
    {
        ImGui::TextDisabled("not published");
        return;
    }

    ImGui::TextDisabled("%s%d  %s%d", ARROW_UP, head.ahead, ARROW_DOWN, head.behind);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%d ahead of and %d behind %s", head.ahead, head.behind,
            head.upstream.c_str());
    }
}

static void render_header_bar(AppState& state)
{
    float padding_y = (scaled(HEADER_HEIGHT) - ImGui::GetFrameHeight()) * 0.5f;
    ImGui::SetCursorPos(ImVec2(scaled(HEADER_PADDING_X), padding_y));

    render_repo_picker(state);
    ImGui::SameLine(0, scaled(HEADER_BUTTON_SPACING));
    render_branch_picker(state);
    render_ahead_behind(state);
    render_sync_button(state, padding_y);

    ImVec2 line_start = ImGui::GetWindowPos();
    line_start.y += scaled(HEADER_HEIGHT);
    ImVec2 line_end = ImVec2(line_start.x + ImGui::GetWindowWidth(), line_start.y);
    ImGui::GetWindowDrawList()->AddLine(line_start, line_end,
        ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
}

// -------------------------------------------------------------------------
// Changes tab
// -------------------------------------------------------------------------

struct FileBadge
{
    char letter = 'M';
    ImVec4 color = theme_colors().modified;
    const char* tooltip = "Modified";
};

static FileBadge file_badge(const FileStatus& file)
{
    FileBadge badge;
    if (file.is_conflicted)
    {
        badge = { '!', theme_colors().conflicted,
                  "Conflicted: finish the merge in an editor or terminal" };
    }
    else if (file.index_status == '?' && file.worktree_status == '?')
    {
        // untracked files show as new, like GitHub Desktop
        badge = { 'A', theme_colors().added, "New file" };
    }
    else if (file.index_status == 'D' || file.worktree_status == 'D')
    {
        badge = { 'D', theme_colors().deleted, "Deleted" };
    }
    else if (file.index_status == 'R')
    {
        badge = { 'R', theme_colors().renamed, "Renamed" };
    }
    else if (file.index_status == 'A')
    {
        const char* tooltip = file.worktree_status == 'M' ? "New file (modified)" : "New file";
        badge = { 'A', theme_colors().added, tooltip };
    }
    return badge;
}

static bool is_ticked(const AppState& state, const FileStatus& file)
{
    return state.unticked_paths.count(file.path) == 0;
}

static int count_ticked(const AppState&)
{
    return frame_ticked_count;
}

// Committing needs a summary and ticked files (amending may change only the message), and
// nothing else changing the repository.
static bool can_commit(const AppState& state)
{
    // Not during a merge or rebase: committing resets the index, which would end it. The
    // conflict banner's Continue finishes it instead.
    bool has_files = count_ticked(state) > 0 || state.is_amend;
    // Nor with conflicted files (a stash restore that conflicted): the conflict markers would
    // be committed and the unmerged state lost
    return !state.active_repo.empty() && has_files && state.commit_summary[0] != '\0' &&
        !state.is_mutation_running && state.repo.operation == RepoOperation::NONE &&
        !has_conflicts(state);
}

// x positions of the badge and the path, after the checkbox
struct FileRowLayout
{
    float badge_x = 0.0f;
    float path_x = 0.0f;
    float path_width = 0.0f;
};

// Case-insensitive (ASCII) substring match; an empty filter matches everything.
static bool matches_filter(const std::string& path, const char* filter)
{
    if (filter[0] == '\0')
    {
        return true;
    }

    size_t filter_len = strlen(filter);
    for (size_t start = 0; start + filter_len <= path.size(); ++start)
    {
        if (_strnicmp(path.c_str() + start, filter, filter_len) == 0)
        {
            return true;
        }
    }
    return false;
}

// Indices into state.repo.files of the files the filter shows.
static void filtered_files(const AppState& state, std::vector<int>& indices)
{
    indices.clear();
    for (int i = 0; i < (int)state.repo.files.size(); ++i)
    {
        if (matches_filter(state.repo.files[i].path, state.file_filter))
        {
            indices.push_back(i);
        }
    }
}

static void select_file(AppState& state, const FileStatus& file)
{
    state.selected_file_path = file.path;
    state.diff = {};
    state.selected_stash_ref.clear();
    state.stash_diff = {};
    request(state, RequestKind::LOAD_DIFF);
}

// Right-click menu on a changed file.
static void render_file_context_menu(AppState& state, const FileStatus& file)
{
    if (!ImGui::BeginPopupContextItem("##filemenu"))
    {
        return;
    }

    if (ImGui::MenuItem("Open in editor", nullptr, false, file.worktree_status != 'D'))
    {
        request_text(state, RequestKind::OPEN_IN_EDITOR, file.path);
    }
    if (file.is_conflicted &&
        ImGui::MenuItem("Mark as resolved", nullptr, false, !state.is_mutation_running))
    {
        request_text(state, RequestKind::MARK_RESOLVED, file.path);
    }
    ImGui::Separator();
    const char* discard_label = state.settings.is_discard_confirmed ? "Discard changes..." :
        "Discard changes";
    if (ImGui::MenuItem(discard_label, nullptr, false, !state.is_mutation_running))
    {
        request_discard(state, file.path);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Copy path"))
    {
        ImGui::SetClipboardText(file.path.c_str());
    }
    bool exists_on_disk = file.worktree_status != 'D';
    if (ImGui::MenuItem("Show in Explorer", nullptr, false, exists_on_disk))
    {
        request_text(state, RequestKind::SHOW_IN_EXPLORER, file.path);
    }
    ImGui::EndPopup();
}

static void render_file_row(AppState& state, int index, const FileRowLayout& layout)
{
    const FileStatus& file = state.repo.files[index];

    // Mixed when only some of its lines are ticked; clicking it then ticks the whole file
    bool ticked = is_ticked(state, file);
    bool is_partial = state.line_selections.count(file.path) != 0;
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, is_partial);
    if (ImGui::Checkbox("##tick", &ticked))
    {
        state.line_selections.erase(file.path);
        if (ticked || is_partial)
        {
            state.unticked_paths.erase(file.path);
        }
        else
        {
            state.unticked_paths[file.path] = true;
        }
    }
    ImGui::PopItemFlag();

    FileBadge badge = file_badge(file);
    ImGui::SameLine(layout.badge_x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(badge.color, "%c", badge.letter);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", badge.tooltip);
    }
    ImGui::SameLine(layout.path_x);

    std::string display_path = file.path;
    if (!display_path.empty() && (display_path.back() == '/' || display_path.back() == '\\'))
    {
        display_path.pop_back();
    }

    bool is_selected = state.selected_file_path == file.path;
    // Text height: the row already sits at the checkbox's text baseline, and the highlight
    // grows by the item spacing to fill the row
    ImVec2 row_size = ImVec2(layout.path_width, ImGui::GetTextLineHeight());
    if (ImGui::Selectable(display_path.c_str(), is_selected, ImGuiSelectableFlags_None,
        row_size) && !is_selected)
    {
        select_file(state, file);
    }
    if (is_selected && should_scroll_to_selection)
    {
        ImGui::SetScrollHereY();
        should_scroll_to_selection = false;
    }
    if (!file.old_path.empty() && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Renamed from: %s", file.old_path.c_str());
    }
    render_file_context_menu(state, file);
}

// Tick-all checkbox for the visible files (mixed when only some are ticked), and the count.
static void render_tick_all(AppState& state)
{
    int total = (int)state.repo.files.size();
    int visible = (int)visible_files.size();
    int ticked = frame_ticked_count;
    if (visible != total)
    {
        ticked = 0;
        for (int index : visible_files)
        {
            ticked += is_ticked(state, state.repo.files[index]) ? 1 : 0;
        }
    }
    bool is_mixed = ticked > 0 && ticked < visible;
    bool is_all = visible > 0 && ticked == visible;

    ImGui::BeginDisabled(visible == 0);
    ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, is_mixed);
    if (ImGui::Checkbox("##tickall", &is_all))
    {
        for (int index : visible_files)
        {
            const std::string& path = state.repo.files[index].path;
            state.line_selections.erase(path);
            if (is_all)
            {
                state.unticked_paths.erase(path);
            }
            else
            {
                state.unticked_paths[path] = true;
            }
        }
    }
    ImGui::PopItemFlag();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (visible == total)
    {
        ImGui::TextDisabled("%d changed file%s", total, total == 1 ? "" : "s");
    }
    else
    {
        ImGui::TextDisabled("%d of %d changed files", visible, total);
    }
    ImGui::Separator();
}

// Up/Down move the selection through the visible files when no text field has focus.
static void handle_file_list_keys(AppState& state)
{
    if (ImGui::GetIO().WantTextInput || visible_files.empty() || is_any_popup_open())
    {
        return;
    }

    int step = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
    {
        step = 1;
    }
    else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
    {
        step = -1;
    }
    if (step == 0)
    {
        return;
    }

    int current = -1;
    for (int i = 0; i < (int)visible_files.size(); ++i)
    {
        if (state.repo.files[visible_files[i]].path == state.selected_file_path)
        {
            current = i;
        }
    }
    int next = current < 0 ? 0 : std::clamp(current + step, 0, (int)visible_files.size() - 1);
    if (next != current)
    {
        select_file(state, state.repo.files[visible_files[next]]);
        should_scroll_to_selection = true;
    }
}

// Conflicts block normal work until resolved, so say so above the list.
static const char* operation_name(RepoOperation operation)
{
    switch (operation)
    {
        case RepoOperation::NONE:
            return "";
        case RepoOperation::MERGE:
            return "merge";
        case RepoOperation::REBASE:
            return "rebase";
        case RepoOperation::CHERRY_PICK:
            return "cherry-pick";
        case RepoOperation::REVERT:
            return "revert";
    }
    return "";
}

// Above the file list while a merge, rebase, cherry-pick or revert is in progress, or files
// are conflicted: what's going on, Continue once nothing is conflicted, and Abort.
static void render_conflict_banner(AppState& state)
{
    RepoOperation operation = state.repo.operation;
    int conflicted = frame_conflicted_count;
    if (operation == RepoOperation::NONE && conflicted == 0)
    {
        return;
    }

    char text[PICKER_LABEL_SIZE];
    if (operation == RepoOperation::NONE)
    {
        snprintf(text, sizeof(text), "%d conflicted file%s. Fix each one in an editor, then "
            "right-click it and choose Mark as resolved.", conflicted, conflicted == 1 ? "" : "s");
    }
    else if (conflicted > 0)
    {
        snprintf(text, sizeof(text), "A %s is in progress with %d conflicted file%s. Fix each "
            "one, then right-click it and choose Mark as resolved.", operation_name(operation),
            conflicted, conflicted == 1 ? "" : "s");
    }
    else
    {
        snprintf(text, sizeof(text), "A %s is in progress. Every conflict is resolved: "
            "continue it to finish.", operation_name(operation));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().conflicted);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();

    if (operation != RepoOperation::NONE)
    {
        ImGui::BeginDisabled(state.is_mutation_running);
        ImGui::BeginDisabled(conflicted > 0);
        char label[COMMIT_LABEL_SIZE];
        snprintf(label, sizeof(label), "Continue %s", operation_name(operation));
        if (ImGui::Button(label))
        {
            request(state, RequestKind::CONTINUE_OPERATION);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        snprintf(label, sizeof(label), "Abort %s", operation_name(operation));
        if (ImGui::Button(label))
        {
            request(state, RequestKind::ABORT_OPERATION);
        }
        ImGui::EndDisabled();
    }
    ImGui::Separator();
}

// The newest stash made on the current branch, or nullptr.
static const StashInfo* current_branch_stash(const AppState& state)
{
    for (const StashInfo& stash : state.repo.stashes)
    {
        if (stash.branch == state.repo.head.name)
        {
            return &stash;
        }
    }
    return nullptr;
}

static void render_stash_row(AppState& state)
{
    const StashInfo* stash = current_branch_stash(state);
    if (stash == nullptr)
    {
        return;
    }

    ImGui::Separator();
    bool is_selected = state.selected_stash_ref == stash->ref;
    if (ImGui::Selectable("Stashed changes", is_selected) && !is_selected)
    {
        state.selected_stash_ref = stash->ref;
        state.stash_diff = {};
        state.selected_file_path.clear();
        state.diff = {};
        request(state, RequestKind::LOAD_STASH_DIFF);
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", stash->subject.c_str());
    }
}

static void render_file_list(AppState& state)
{
    if (state.active_repo.empty())
    {
        return;
    }
    if (state.repo.files.empty())
    {
        ImGui::TextDisabled("No local changes");
        render_stash_row(state);
        return;
    }
    render_conflict_banner(state);

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "Filter files", state.file_filter,
        sizeof(state.file_filter));
    filtered_files(state, visible_files);
    handle_file_list_keys(state);
    render_tick_all(state);
    if (visible_files.empty())
    {
        ImGui::TextDisabled("No files match the filter");
        return;
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    FileRowLayout layout;
    layout.badge_x = ImGui::GetCursorPosX() + ImGui::GetFrameHeight() + style.ItemSpacing.x;
    layout.path_x = layout.badge_x + ImGui::CalcTextSize("M").x + style.ItemSpacing.x * 2;
    layout.path_width = ImGui::GetContentRegionAvail().x - layout.path_x;

    ImGuiListClipper clipper;
    clipper.Begin((int)visible_files.size());
    for (int i = 0; i < (int)visible_files.size() && should_scroll_to_selection; ++i)
    {
        if (state.repo.files[visible_files[i]].path == state.selected_file_path)
        {
            clipper.IncludeItemByIndex(i); // so the selected row exists to scroll to
        }
    }
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            // By path: an open right-click menu must stay on its file when a refresh reorders
            ImGui::PushID(state.repo.files[visible_files[i]].path.c_str());
            render_file_row(state, visible_files[i], layout);
            ImGui::PopID();
        }
    }
    render_stash_row(state);
}

static void commit(AppState& state)
{
    LOG_INFO("Commit: summary='%s' branch='%s'", state.commit_summary,
        state.repo.head.name.c_str());
    request(state, RequestKind::COMMIT);
}

// "Amend last commit" checkbox; ticking it loads the last commit's message to edit.
static void render_amend_checkbox(AppState& state)
{
    ImGui::BeginDisabled(state.repo.commits.empty());
    if (ImGui::Checkbox("Amend last commit", &state.is_amend) && state.is_amend)
    {
        request(state, RequestKind::LOAD_LAST_COMMIT);
    }
    ImGui::EndDisabled();
    if (state.is_amend && state.is_last_commit_pushed)
    {
        ImGui::SameLine();
        ImGui::TextColored(theme_colors().conflicted, "already pushed");
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("This commit is on a remote branch. Amending rewrites published "
                "history; others who pulled it will have to reconcile.");
        }
    }
}

// The padding inside the left column's panels. Pop it after BeginChild.
static void push_panel_padding()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
        ImVec2(scaled(PANEL_PADDING_X), scaled(PANEL_PADDING_Y)));
}

static void render_commit_footer(AppState& state, float width)
{
    push_panel_padding();
    ImGui::BeginChild("##commitfooter", ImVec2(width, scaled(COMMIT_FOOTER_HEIGHT)),
        ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    bool has_repo = !state.active_repo.empty();
    float input_width = ImGui::GetContentRegionAvail().x;
    ImGui::BeginDisabled(!has_repo);

    // Commit messages are text the user writes: the monospace font, like an editor
    ImGui::PushFont(mono_font(), 0.0f);
    ImGui::SetNextItemWidth(input_width);
    ImGui::InputTextWithHint("##summary", "Summary (required)",
        state.commit_summary, sizeof(state.commit_summary));
    ImGui::Spacing();
    ImGui::InputTextMultiline("##description", state.commit_description,
        sizeof(state.commit_description),
        ImVec2(input_width, scaled(COMMIT_DESCRIPTION_HEIGHT)));
    ImGui::PopFont();
    ImGui::Spacing();

    render_amend_checkbox(state);

    int ticked = count_ticked(state);
    ImGui::BeginDisabled(!can_commit(state));
    char label[COMMIT_LABEL_SIZE];
    const std::string& current = state.repo.head.name;
    const char* branch = current.empty() ? "branch" : current.c_str();
    if (state.is_amend)
    {
        snprintf(label, sizeof(label), "Amend last commit (%d file%s)", ticked,
            ticked == 1 ? "" : "s");
    }
    else
    {
        snprintf(label, sizeof(label), "Commit %d file%s to %s", ticked,
            ticked == 1 ? "" : "s", branch);
    }
    if (ImGui::Button(label, ImVec2(input_width, 0)))
    {
        commit(state);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Ctrl+Enter");
    }

    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

static void render_changes_tab(AppState& state)
{
    ImVec2 available = ImGui::GetContentRegionAvail();

    float list_height = available.y - scaled(COMMIT_FOOTER_HEIGHT);
    push_panel_padding();
    ImGui::BeginChild("##filelist", ImVec2(available.x, list_height),
        ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    render_file_list(state);
    ImGui::EndChild();

    render_commit_footer(state, available.x);
}

// -------------------------------------------------------------------------
// History tab
// -------------------------------------------------------------------------

// Two fixed-height lines: the subject, then hash, author and date. Nothing is right-aligned,
// so long relative dates ("2 years, 3 months ago") can't overlap other text.
static void select_commit(AppState& state, const CommitInfo& commit)
{
    state.selected_commit_hash = commit.full_hash;
    state.commit_details = {};
    state.selected_commit_file.clear();
    state.commit_diff = {};
    request(state, RequestKind::LOAD_COMMIT);
}

// Two fixed-height lines: the subject, then hash, author and date. Nothing is right-aligned,
// so long relative dates ("2 years, 3 months ago") can't overlap other text.
// Where the history graph goes in each commit row: the lanes' width, and the room it takes
// before the text.
struct GraphLayout
{
    float lane_width = 0.0f;
    float width = 0.0f;
};

static GraphLayout graph_layout(int lanes)
{
    GraphLayout layout;
    if (lanes <= 0)
    {
        return layout;
    }
    layout.lane_width = std::min(scaled(GRAPH_LANE_WIDTH), scaled(GRAPH_MAX_WIDTH) / lanes);
    layout.width = layout.lane_width * lanes + ImGui::GetStyle().ItemSpacing.x;
    return layout;
}

// One commit's slice of the graph: its lines (upper half: top edge to middle; lower half:
// middle to bottom edge, so rows join up) and its dot. left is the graph's left edge.
static void draw_graph_row(const GraphRow& row, const GraphLayout& layout, float left,
    float top, float bottom, bool is_merge, bool is_selected)
{
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ThemeColors& colors = theme_colors();
    float middle = (top + bottom) * 0.5f;
    float thickness = scaled(GRAPH_LINE_THICKNESS);
    for (const GraphEdge& edge : row.edges)
    {
        float x0 = left + layout.lane_width * (edge.from_lane + 0.5f);
        float x1 = left + layout.lane_width * (edge.to_lane + 0.5f);
        float y0 = edge.is_lower ? middle : top;
        float y1 = edge.is_lower ? bottom : middle;
        ImU32 color = colors.graph[edge.color % GRAPH_COLOR_COUNT];
        if (edge.from_lane == edge.to_lane)
        {
            draw->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), color, thickness);
        }
        else
        {
            float bend = (y0 + y1) * 0.5f;
            draw->AddBezierCubic(ImVec2(x0, y0), ImVec2(x0, bend), ImVec2(x1, bend),
                ImVec2(x1, y1), color, thickness);
        }
    }

    ImVec2 dot = ImVec2(left + layout.lane_width * (row.lane + 0.5f), middle);
    float radius = scaled(GRAPH_DOT_RADIUS);
    ImU32 color = colors.graph[row.color % GRAPH_COLOR_COUNT];
    if (is_merge)
    {
        // Hollow over the lines meeting in it
        ImU32 fill = ImGui::GetColorU32(is_selected ? ImGuiCol_Header : ImGuiCol_WindowBg);
        draw->AddCircleFilled(dot, radius, fill);
        draw->AddCircle(dot, radius, color, 0, scaled(GRAPH_RING_THICKNESS));
    }
    else
    {
        draw->AddCircleFilled(dot, radius, color);
    }
}

static void render_commit_row(AppState& state, const CommitInfo& commit,
    const GraphRow* graph_row, const GraphLayout& layout)
{
    bool is_selected = commit.full_hash == state.selected_commit_hash;
    ImVec2 row_start = ImGui::GetCursorPos();
    ImVec2 row_screen_start = ImGui::GetCursorScreenPos();
    float row_height = ImGui::GetTextLineHeightWithSpacing() * 2;
    if (ImGui::Selectable("##commit", is_selected, ImGuiSelectableFlags_AllowOverlap,
        ImVec2(0, row_height)) && !is_selected)
    {
        select_commit(state, commit);
    }
    if (is_selected && should_scroll_to_selection)
    {
        ImGui::SetScrollHereY();
        should_scroll_to_selection = false;
    }
    if (ImGui::BeginPopupContextItem("##commitmenu"))
    {
        if (ImGui::MenuItem("Copy SHA"))
        {
            ImGui::SetClipboardText(commit.full_hash.c_str());
        }
        if (ImGui::MenuItem("Copy short SHA"))
        {
            ImGui::SetClipboardText(commit.hash.c_str());
        }
        if (ImGui::MenuItem("Copy subject"))
        {
            ImGui::SetClipboardText(commit.subject.c_str());
        }
        ImGui::EndPopup();
    }

    float text_x = row_start.x + layout.width;
    ImGui::SetCursorPos(ImVec2(text_x, row_start.y));
    ImGui::TextUnformatted(commit.subject.c_str());
    ImGui::SetCursorPosX(text_x);
    render_hash(commit.hash);
    ImGui::SameLine();
    ImGui::TextDisabled("%s, %s", commit.author.c_str(), commit.date.c_str());
    ImGui::Separator();

    // Drawn last, over the highlight and the separator, from this row's top to the next's
    if (graph_row != nullptr)
    {
        draw_graph_row(*graph_row, layout, row_screen_start.x, row_screen_start.y,
            ImGui::GetCursorScreenPos().y, commit.parents.size() > 1, is_selected);
    }
}

// Up/Down move the commit selection when no text field has focus.
static void handle_history_keys(AppState& state)
{
    const std::vector<CommitInfo>& commits = state.repo.commits;
    if (ImGui::GetIO().WantTextInput || commits.empty() || is_any_popup_open())
    {
        return;
    }

    int step = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
    {
        step = 1;
    }
    else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
    {
        step = -1;
    }
    if (step == 0)
    {
        return;
    }

    int current = -1;
    for (int i = 0; i < (int)commits.size(); ++i)
    {
        if (commits[i].full_hash == state.selected_commit_hash)
        {
            current = i;
        }
    }
    int next = current < 0 ? 0 : std::clamp(current + step, 0, (int)commits.size() - 1);
    if (next != current)
    {
        select_commit(state, commits[next]);
        should_scroll_to_selection = true;
    }
}

static void render_history_tab(AppState& state)
{
    push_panel_padding();
    ImGui::BeginChild("##historylist", ImGui::GetContentRegionAvail(),
        ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();

    if (state.active_repo.empty())
    {
        ImGui::EndChild();
        return;
    }
    if (state.repo.commits.empty())
    {
        ImGui::TextDisabled("No commits on this branch.");
        ImGui::EndChild();
        return;
    }

    handle_history_keys(state);
    ImGuiListClipper clipper;
    clipper.Begin((int)state.repo.commits.size());
    for (int i = 0; i < (int)state.repo.commits.size() && should_scroll_to_selection; ++i)
    {
        if (state.repo.commits[i].full_hash == state.selected_commit_hash)
        {
            clipper.IncludeItemByIndex(i);
        }
    }
    const std::vector<GraphRow>& graph = state.repo.graph;
    GraphLayout layout = graph_layout(state.repo.graph_lanes);
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            ImGui::PushID(state.repo.commits[i].full_hash.c_str());
            const GraphRow* graph_row = i < (int)graph.size() ? &graph[i] : nullptr;
            render_commit_row(state, state.repo.commits[i], graph_row, layout);
            ImGui::PopID();
        }
    }

    ImGui::EndChild();
}

// -------------------------------------------------------------------------
// Left column
// -------------------------------------------------------------------------

// Tab flags that force the tab for state.nav_mode open when it differs from the tab shown
// last frame (the View menu or a shortcut changed it).
static ImGuiTabItemFlags tab_flags(const AppState& state, NavMode tab)
{
    bool is_forced = state.nav_mode != shown_nav_mode && state.nav_mode == tab;
    return is_forced ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
}

// Record that tab is the one ImGui is showing. A click on a tab updates state.nav_mode; a
// pending forced switch wins until ImGui has applied it.
static void on_tab_shown(AppState& state, NavMode tab)
{
    if (state.nav_mode == shown_nav_mode)
    {
        state.nav_mode = tab;
    }
    shown_nav_mode = tab;
}

static void render_left_column(AppState& state)
{
    if (!ImGui::BeginTabBar("##navtabs"))
    {
        return;
    }

    if (ImGui::BeginTabItem("Changes", nullptr, tab_flags(state, NavMode::CHANGES)))
    {
        on_tab_shown(state, NavMode::CHANGES);
        render_changes_tab(state);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("History", nullptr, tab_flags(state, NavMode::HISTORY)))
    {
        on_tab_shown(state, NavMode::HISTORY);
        render_history_tab(state);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

// -------------------------------------------------------------------------
// Right content
// -------------------------------------------------------------------------

// The full-width tint behind an added or removed line, drawn before anything on the row.
static void render_diff_background(DiffLineKind kind, float line_height, float window_x,
    float window_width)
{
    ImU32 background = 0;
    if (kind == DiffLineKind::ADDED)
    {
        background = theme_colors().diff_added_background;
    }
    else if (kind == DiffLineKind::REMOVED)
    {
        background = theme_colors().diff_removed_background;
    }
    if (background == 0)
    {
        return;
    }

    float y = ImGui::GetCursorScreenPos().y;
    ImVec2 top_left = ImVec2(window_x, y);
    ImVec2 bottom_right = ImVec2(window_x + window_width + DIFF_BACKGROUND_OVERSCAN,
        y + line_height);
    ImGui::GetWindowDrawList()->AddRectFilled(top_left, bottom_right, background);
}

static void render_diff_line(const char* start, const char* end, DiffLineKind kind)
{
    ImVec4 text_color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    switch (kind)
    {
        case DiffLineKind::ADDED:
            text_color = theme_colors().diff_added_text;
            break;
        case DiffLineKind::REMOVED:
            text_color = theme_colors().diff_removed_text;
            break;
        case DiffLineKind::HUNK:
            text_color = theme_colors().diff_hunk_text;
            break;
        case DiffLineKind::HEADER:
            text_color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
            break;
        case DiffLineKind::CONTEXT:
            break;
    }

    ImGui::PushStyleColor(ImGuiCol_Text, text_color);
    ImGui::TextUnformatted(start, end);
    ImGui::PopStyleColor();
}

static bool is_change_line(const DiffLine& line)
{
    return line.kind == DiffLineKind::ADDED || line.kind == DiffLineKind::REMOVED;
}

// Lines can be picked in the Changes tab for a file changed in place: not for new, deleted,
// renamed, binary or conflicted files, whose patches can't be cut up.
static bool can_pick_lines(const AppState& state, const DiffView& view)
{
    const FileStatus* selected = nullptr;
    for (const FileStatus& file : state.repo.files)
    {
        if (file.path == state.selected_file_path)
        {
            selected = &file;
        }
    }
    if (selected == nullptr || selected->is_conflicted || !selected->old_path.empty() ||
        (selected->index_status == '?' && selected->worktree_status == '?'))
    {
        return false;
    }

    return view.has_changes && !view.is_whole_file;
}

// Include or leave out the change lines in [begin, end). A file with every change included
// goes back to plainly ticked, and one with none to unticked.
static void set_lines_included(AppState& state, const DiffView& view, int begin, int end,
    bool is_included)
{
    const std::string& path = state.selected_file_path;
    LineSelection& selection = state.line_selections[path];
    if (selection.diff_text != view.text)
    {
        bool is_file_ticked = state.unticked_paths.count(path) == 0;
        selection.diff_text = view.text;
        selection.is_excluded.assign(view.lines.size(), is_file_ticked ? 0 : 1);
    }
    for (int i = begin; i < end; ++i)
    {
        selection.is_excluded[i] = is_included ? 0 : 1;
    }

    int changes = 0;
    int excluded = 0;
    for (int i = 0; i < (int)view.lines.size(); ++i)
    {
        if (is_change_line(view.lines[i]))
        {
            ++changes;
            excluded += selection.is_excluded[i] != 0 ? 1 : 0;
        }
    }
    if (excluded == changes)
    {
        state.line_selections.erase(path);
        state.unticked_paths[path] = true;
        return;
    }
    state.unticked_paths.erase(path);
    if (excluded == 0)
    {
        state.line_selections.erase(path);
    }
}

// The checkbox in the gutter of a change line (that line) or a hunk header (all its lines),
// drawn small enough to fit a text row. Other lines get the same blank space.
static void render_line_pick(AppState& state, const DiffView& view, int index, float size)
{
    // As tall as the text beside it: a taller item would change the row height the clipper
    // was told
    const DiffLine& line = view.lines[index];
    float height = ImGui::GetTextLineHeight();
    if (!is_change_line(line) && line.kind != DiffLineKind::HUNK)
    {
        ImGui::Dummy(ImVec2(size, height));
        return;
    }

    // A hunk covers the lines up to the next hunk or file header
    int begin = index;
    int end = index + 1;
    if (line.kind == DiffLineKind::HUNK)
    {
        begin = index + 1;
        end = begin;
        while (end < (int)view.lines.size() && view.lines[end].kind != DiffLineKind::HUNK &&
            view.lines[end].kind != DiffLineKind::HEADER)
        {
            ++end;
        }
    }
    // Count with the selection looked up once: a hunk can hold every line of a huge diff
    const std::vector<char>* excluded = nullptr;
    auto selection = state.line_selections.find(state.selected_file_path);
    if (selection != state.line_selections.end() && selection->second.diff_text == view.text)
    {
        excluded = &selection->second.is_excluded;
    }
    bool is_file_ticked = state.unticked_paths.count(state.selected_file_path) == 0;
    int changes = 0;
    int included = 0;
    for (int i = begin; i < end; ++i)
    {
        if (!is_change_line(view.lines[i]))
        {
            continue;
        }
        ++changes;
        if (excluded == nullptr)
        {
            included += is_file_ticked ? 1 : 0;
        }
        else
        {
            included += i >= (int)excluded->size() || (*excluded)[i] == 0 ? 1 : 0;
        }
    }
    if (changes == 0)
    {
        ImGui::Dummy(ImVec2(size, height));
        return;
    }

    ImGui::PushID(index);
    ImVec2 position = ImGui::GetCursorScreenPos();
    bool is_clicked = ImGui::InvisibleButton("##pick", ImVec2(size, height));
    ImGui::PopID();
    bool is_hovered = ImGui::IsItemHovered();
    if (is_hovered)
    {
        ImGui::SetTooltip(line.kind == DiffLineKind::HUNK ? "Include this hunk" :
            "Include this line");
    }

    float inset = std::floor(height * LINE_PICK_INSET);
    float box_size = height - inset * 2.0f;
    float box_x = position.x + std::floor((size - box_size) * 0.5f);
    ImVec2 box_min = ImVec2(box_x, position.y + inset);
    ImVec2 box_max = ImVec2(box_x + box_size, position.y + inset + box_size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    float rounding = ImGui::GetStyle().FrameRounding * LINE_PICK_ROUNDING;
    draw->AddRectFilled(box_min, box_max,
        ImGui::GetColorU32(is_hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), rounding);
    draw->AddRect(box_min, box_max, ImGui::GetColorU32(ImGuiCol_Border), rounding);
    float box = box_max.x - box_min.x;
    if (included == changes)
    {
        float pad = std::floor(box * LINE_PICK_MARK_PAD);
        ImGui::RenderCheckMark(draw, ImVec2(box_min.x + pad, box_min.y + pad),
            ImGui::GetColorU32(ImGuiCol_CheckMark), box - pad * 2.0f);
    }
    else if (included > 0)
    {
        float pad = std::floor(box * LINE_PICK_MIXED_PAD);
        draw->AddRectFilled(ImVec2(box_min.x + pad, box_min.y + pad),
            ImVec2(box_max.x - pad, box_max.y - pad), ImGui::GetColorU32(ImGuiCol_CheckMark));
    }

    if (is_clicked)
    {
        set_lines_included(state, view, begin, end, included != changes);
    }
}

// Only the visible lines are drawn; the content width comes from the widest line so the
// horizontal scroll range covers lines that aren't drawn.
// With pick_state, change lines and hunks get checkboxes for a partial commit. A one-file
// diff skips its header lines ("diff --git", "index", "---", "+++"): the file is already
// selected. Diffs of several files (a stash) keep them, to show where each file starts.
static void render_diff(const DiffView& view, const char* id, AppState* pick_state,
    bool is_one_file)
{
    ImGui::PushFont(mono_font(), 0.0f);
    float char_width = ImGui::CalcTextSize("M").x;
    float line_height = ImGui::GetTextLineHeightWithSpacing();
    float gutter = pick_state != nullptr ? line_height + ImGui::GetStyle().ItemSpacing.x : 0.0f;
    ImGui::SetNextWindowContentSize(ImVec2(gutter + view.max_columns * char_width, 0.0f));
    ImGui::BeginChild(id, ImGui::GetContentRegionAvail(), false,
        ImGuiWindowFlags_HorizontalScrollbar);

    if (view.lines.empty())
    {
        ImGui::TextDisabled("(no diff output)");
        ImGui::EndChild();
        ImGui::PopFont();
        return;
    }

    float window_x = ImGui::GetWindowPos().x;
    float window_width = ImGui::GetWindowSize().x;
    const char* text = view.text.c_str();

    int first = 0;
    while (is_one_file && first < (int)view.lines.size() &&
        view.lines[first].kind == DiffLineKind::HEADER)
    {
        ++first;
    }
    if (first == (int)view.lines.size())
    {
        first = 0; // nothing but headers (a mode change): show them
    }

    ImGuiListClipper clipper;
    clipper.Begin((int)view.lines.size() - first, line_height);
    while (clipper.Step())
    {
        for (int i = first + clipper.DisplayStart; i < first + clipper.DisplayEnd; ++i)
        {
            const DiffLine& line = view.lines[i];
            const char* start = text + line.start;
            render_diff_background(line.kind, line_height, window_x, window_width);
            if (pick_state != nullptr)
            {
                render_line_pick(*pick_state, view, i, line_height);
                ImGui::SameLine(gutter);
            }
            render_diff_line(start, start + line.length, line.kind);
        }
    }

    ImGui::EndChild();
    ImGui::PopFont();
}

static void render_centered_hint(const char* text, float y)
{
    float text_width = ImGui::CalcTextSize(text).x;
    ImGui::SetCursorPos(ImVec2((ImGui::GetContentRegionAvail().x - text_width) * 0.5f, y));
    ImGui::PushStyleColor(ImGuiCol_Text, theme_colors().hint);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

static void render_git_missing(ImVec2 available)
{
    const char* lines[] = {
        "Git is not installed or could not be found.",
        "Install Git for Windows from git-scm.com and make sure git is on PATH,",
        "then restart Surume.",
    };
    float line_height = ImGui::GetTextLineHeightWithSpacing();
    float y = (available.y - line_height * 3) * 0.5f;
    for (const char* line : lines)
    {
        float text_width = ImGui::CalcTextSize(line).x;
        ImGui::SetCursorPos(ImVec2((available.x - text_width) * 0.5f, y));
        ImGui::TextUnformatted(line);
        y += line_height;
    }
}

static void render_empty_state(AppState& state, ImVec2 available)
{
    if (!can_open_repos(state))
    {
        render_git_missing(available);
        return;
    }

    float button_height = ImGui::GetFrameHeightWithSpacing();
    float button_x = (available.x - scaled(EMPTY_STATE_BUTTON_WIDTH)) * 0.5f;
    ImGui::SetCursorPos(ImVec2(button_x, (available.y - button_height * 3) * 0.5f));
    if (ImGui::Button("Open repository...", ImVec2(scaled(EMPTY_STATE_BUTTON_WIDTH), 0)))
    {
        request(state, RequestKind::OPEN_REPO_DIALOG);
    }
    ImGui::SetCursorPosX(button_x);
    if (ImGui::Button("Clone repository...", ImVec2(scaled(EMPTY_STATE_BUTTON_WIDTH), 0)))
    {
        state.is_clone_modal_requested = true;
    }

    float text_width = ImGui::CalcTextSize("No repository open").x;
    ImGui::SetCursorPosX((available.x - text_width) * 0.5f);
    ImGui::TextDisabled("No repository open");
}

// Show the diff, or a placeholder for binary files and diffs over the size limit.
// With pick_state, lines can be picked for a partial commit (see render_diff).
static void render_diff_or_placeholder(DiffView& view, ImVec2 available, const char* id,
    AppState* pick_state, bool is_one_file)
{
    float hint_y = available.y * EMPTY_HINT_Y_FRACTION;
    if (view.is_binary)
    {
        render_centered_hint("Binary file changed. No text diff to show.", hint_y);
        return;
    }
    if (view.text.size() > LARGE_DIFF_BYTES && !view.is_large_confirmed)
    {
        char message[PICKER_LABEL_SIZE];
        snprintf(message, sizeof(message), "This diff is large (%.1f MB).",
            view.text.size() / BYTES_PER_MEGABYTE);
        render_centered_hint(message, hint_y);
        float button_width = scaled(EMPTY_STATE_BUTTON_WIDTH);
        ImGui::SetCursorPosX((available.x - button_width) * 0.5f);
        if (ImGui::Button("Show anyway", ImVec2(button_width, 0)))
        {
            view.is_large_confirmed = true;
        }
        return;
    }
    render_diff(view, id, pick_state, is_one_file);
}

// Commit header, changed files, and the selected file's diff for the History tab.
static void render_commit_pane(AppState& state, ImVec2 available)
{
    const CommitDetails& details = state.commit_details;
    if (details.full_hash.empty())
    {
        render_centered_hint("Loading commit...", available.y * EMPTY_HINT_Y_FRACTION);
        return;
    }

    ImGui::BeginChild("##commitinfo", ImVec2(0, available.y * COMMIT_INFO_FRACTION), false);
    ImGui::PushFont(mono_font(), 0.0f);
    ImGui::TextWrapped("%s", details.message.c_str());
    ImGui::PopFont();
    ImGui::Spacing();
    ImGui::TextDisabled("%s <%s>  %s", details.author.c_str(), details.email.c_str(),
        details.date.c_str());
    ImGui::SameLine();
    render_hash(details.full_hash);
    ImGui::Separator();
    for (int i = 0; i < (int)details.files.size(); ++i)
    {
        const FileStatus& file = details.files[i];
        ImGui::PushID(file.path.c_str());
        FileBadge badge = file_badge(file);
        ImGui::TextColored(badge.color, "%c", file.index_status);
        ImGui::SameLine();
        bool is_selected = file.path == state.selected_commit_file;
        if (ImGui::Selectable(file.path.c_str(), is_selected) && !is_selected)
        {
            state.selected_commit_file = file.path;
            state.commit_diff = {};
            request(state, RequestKind::LOAD_COMMIT_DIFF);
        }
        if (!file.old_path.empty() && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Renamed from: %s", file.old_path.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::Separator();

    ImVec2 diff_area = ImGui::GetContentRegionAvail();
    if (state.selected_commit_file.empty())
    {
        render_centered_hint("Select a file to view its changes",
            ImGui::GetCursorPosY() + diff_area.y * EMPTY_HINT_Y_FRACTION);
        return;
    }
    render_diff_or_placeholder(state.commit_diff, diff_area, "##commitdiff", nullptr, true);
}

// Restore / Discard buttons over the stash's diff.
static void render_stash_pane(AppState& state)
{
    ImGui::BeginDisabled(state.is_mutation_running);
    if (ImGui::Button("Restore", ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        request_text(state, RequestKind::STASH_POP, state.selected_stash_ref);
    }
    ImGui::SameLine();
    const char* discard_label = state.settings.is_stash_drop_confirmed ? "Discard..." : "Discard";
    if (ImGui::Button(discard_label, ImVec2(scaled(DIALOG_BUTTON_WIDTH), 0)))
    {
        if (state.settings.is_stash_drop_confirmed)
        {
            is_drop_stash_modal_requested = true;
        }
        else
        {
            request_text(state, RequestKind::STASH_DROP, state.selected_stash_ref);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Stashed changes");
    ImGui::Separator();
    render_diff_or_placeholder(state.stash_diff, ImGui::GetContentRegionAvail(),
        "##stashdiff", nullptr, false);
}

// The last error at the bottom of the right pane, with Git's own output behind Details and an
// x to dismiss it.
static void render_status_message(AppState& state, ImVec2 available)
{
    if (state.status_message.empty())
    {
        return;
    }
    if (state.status_details.empty() || state.status_details == state.status_message)
    {
        is_status_details_open = false;
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    float line_height = ImGui::GetFrameHeightWithSpacing();
    float details_height = is_status_details_open ? scaled(STATUS_DETAILS_HEIGHT) : 0.0f;
    float margin_x = scaled(STATUS_MESSAGE_MARGIN_X);
    float top = available.y - line_height - details_height - scaled(STATUS_MESSAGE_MARGIN_BOTTOM);
    ImGui::SetCursorPos(ImVec2(margin_x, top));
    ImGui::BeginChild("##status", ImVec2(available.x - margin_x * 2.0f,
        line_height + details_height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);

    if (ImGui::SmallButton("x"))
    {
        state.status_message.clear();
        state.status_details.clear();
        is_status_details_open = false;
    }
    ImGui::SameLine();
    bool has_details = !state.status_details.empty() &&
        state.status_details != state.status_message;
    if (has_details)
    {
        if (ImGui::SmallButton(is_status_details_open ? "Hide details" : "Details"))
        {
            is_status_details_open = !is_status_details_open;
        }
        ImGui::SameLine();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(theme_colors().error_text, "%s", state.status_message.c_str());

    if (is_status_details_open)
    {
        ImGui::PushFont(mono_font(), 0.0f);
        ImGui::InputTextMultiline("##statusdetails", (char*)state.status_details.c_str(),
            state.status_details.size() + 1,
            ImVec2(-FLT_MIN, details_height - style.ItemSpacing.y),
            ImGuiInputTextFlags_ReadOnly);
        ImGui::PopFont();
    }
    ImGui::EndChild();
}

static void render_right_content(AppState& state)
{
    ImVec2 available = ImGui::GetContentRegionAvail();

    if (state.active_repo.empty())
    {
        render_empty_state(state, available);
    }
    else if (state.nav_mode == NavMode::HISTORY)
    {
        if (state.selected_commit_hash.empty())
        {
            float hint_y = available.y * EMPTY_HINT_Y_FRACTION;
            render_centered_hint("Select a commit to view its changes", hint_y);
        }
        else
        {
            render_commit_pane(state, available);
        }
    }
    else if (!state.selected_stash_ref.empty() && current_branch_stash(state) != nullptr &&
        current_branch_stash(state)->ref == state.selected_stash_ref)
    {
        render_stash_pane(state);
    }
    else if (state.selected_file_path.empty())
    {
        float hint_y = available.y * EMPTY_HINT_Y_FRACTION;
        render_centered_hint("Select a file to view its diff", hint_y);
    }
    else
    {
        AppState* pick_state = can_pick_lines(state, state.diff) ? &state : nullptr;
        render_diff_or_placeholder(state.diff, available, "##diffview", pick_state, true);
    }

    render_status_message(state, available);
}

// -------------------------------------------------------------------------
// Splitter
// -------------------------------------------------------------------------

static void render_splitter(AppState& state, float height)
{
    ImVec2 top_left = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##splitter", ImVec2(scaled(SPLITTER_WIDTH), height));

    bool is_active = ImGui::IsItemActive();
    bool is_hovered = ImGui::IsItemHovered();
    float delta = ImGui::GetIO().MouseDelta.x;
    if (is_active && delta != 0.0f)
    {
        // Stored unscaled so the layout is the same on every monitor
        state.left_column_width = std::clamp(state.left_column_width + delta / ui_scale,
            MIN_COLUMN_WIDTH, MAX_COLUMN_WIDTH);
    }
    if (ImGui::IsItemDeactivated())
    {
        request(state, RequestKind::SAVE_SETTINGS);
    }
    if (is_active || is_hovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    ImGuiCol color_id = ImGuiCol_Separator;
    if (is_active)
    {
        color_id = ImGuiCol_SeparatorActive;
    }
    else if (is_hovered)
    {
        color_id = ImGuiCol_SeparatorHovered;
    }
    ImVec2 bottom_right = ImVec2(top_left.x + scaled(SPLITTER_WIDTH), top_left.y + height);
    ImGui::GetWindowDrawList()->AddRectFilled(top_left, bottom_right,
        ImGui::GetColorU32(color_id));
}

// -------------------------------------------------------------------------

// App-wide keyboard shortcuts.
static void handle_shortcuts(AppState& state)
{
    // Not under a modal or an open menu: their keys are theirs
    if (is_any_popup_open())
    {
        return;
    }

    // Raw key state: the commit message box owns Enter while it has focus, and Ctrl+Enter
    // should commit from there too
    bool is_enter_pressed = ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (ImGui::GetIO().KeyCtrl && is_enter_pressed && state.nav_mode == NavMode::CHANGES &&
        can_commit(state))
    {
        commit(state);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_A) &&
        !state.active_repo.empty() && !state.settings.editor_path.empty())
    {
        request_text(state, RequestKind::OPEN_IN_EDITOR, "");
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_O) &&
        can_open_repos(state))
    {
        state.is_clone_modal_requested = true;
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O) && can_open_repos(state))
    {
        request(state, RequestKind::OPEN_REPO_DIALOG);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_N) &&
        !state.active_repo.empty())
    {
        state.is_new_branch_modal_requested = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false) && !state.active_repo.empty())
    {
        request(state, RequestKind::REFRESH);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_1))
    {
        state.nav_mode = NavMode::CHANGES;
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_2))
    {
        state.nav_mode = NavMode::HISTORY;
    }

    SyncPlan plan = plan_sync(state);
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_T) &&
        !plan.remote.empty() && !state.is_mutation_running)
    {
        request_sync(state, RequestKind::FETCH, plan);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P) &&
        !state.repo.head.upstream.empty() && !plan.remote.empty() && !has_conflicts(state) &&
        !state.is_mutation_running)
    {
        request_sync(state, RequestKind::PULL, plan);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_P))
    {
        push_or_publish(state, plan);
    }
}

// Escape closes the innermost menu, picker or combo: keyboard navigation, which would, is off.
// Dialogs close themselves (is_escape_pressed).
static void close_popup_on_escape()
{
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.OpenPopupStack.Size == 0 ||
        !ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, ImGuiKeyOwner_Any))
    {
        return;
    }
    const ImGuiWindow* top = g.OpenPopupStack.back().Window;
    if (top != nullptr && (top->Flags & ImGuiWindowFlags_Modal) != 0)
    {
        return;
    }
    ImGui::ClosePopupToLevel(g.OpenPopupStack.Size - 1, true);
}

void gui_render(AppState& state)
{
    ui_scale = ImGui::GetStyle().FontScaleDpi;
    count_files(state);
    if (is_first_frame)
    {
        LOG_INFO("gui_render: first frame, display=%.0fx%.0f",
            ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
        is_first_frame = false;
    }

    close_popup_on_escape();
    handle_shortcuts(state);

    open_requested_modals(state);
    render_about_modal();
    render_settings_modal(state);
    render_clone_modal(state);
    render_new_branch_modal(state);
    render_delete_branch_modal(state);
    render_discard_modal(state);
    render_switch_modal(state);
    render_drop_stash_modal(state);

    render_menu_bar(state);

    const ImGuiIO& io = ImGui::GetIO();
    float menu_height = state.title_bar.height > 0.0f ? state.title_bar.height :
        ImGui::GetFrameHeight();
    float total_width = io.DisplaySize.x;
    float total_height = io.DisplaySize.y - menu_height;
    float content_height = total_height - scaled(HEADER_HEIGHT);
    float left_width = scaled(state.left_column_width);
    float right_width = total_width - left_width - scaled(SPLITTER_WIDTH);

    ImGui::SetNextWindowPos(ImVec2(0, menu_height));
    ImGui::SetNextWindowSize(ImVec2(total_width, total_height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##main", nullptr, MAIN_WINDOW_FLAGS);
    ImGui::PopStyleVar(3);

    render_header_bar(state);
    ImGui::SetCursorPos(ImVec2(0, scaled(HEADER_HEIGHT)));

    ImGui::BeginChild("##leftcolumn", ImVec2(left_width, content_height), false,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    render_left_column(state);
    ImGui::EndChild();

    ImGui::SameLine(0, 0);
    render_splitter(state, content_height);
    ImGui::SameLine(0, 0);

    // The canvas: the theme's colour and pattern, under the diff and the hints
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme_colors().viewer);
    ImGui::BeginChild("##rightcolumn", ImVec2(right_width, content_height), false);
    ImGui::PopStyleColor();
    ImVec2 canvas_min = ImGui::GetWindowPos();
    ImVec2 canvas_max = ImVec2(canvas_min.x + ImGui::GetWindowWidth(),
        canvas_min.y + ImGui::GetWindowHeight());
    theme_draw_pattern(ImGui::GetWindowDrawList(), canvas_min, canvas_max, ui_scale);
    render_right_content(state);
    ImGui::EndChild();

    ImGui::End();
    last_frame_popup_count = ImGui::GetCurrentContext()->OpenPopupStack.Size;
}
