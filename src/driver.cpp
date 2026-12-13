#include "driver.hpp"

#ifdef SURUME_TOOLS

#include "git.hpp"
#include "log.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// Script commands, one per line ('#' starts a comment). A target names an item by its label:
// the visible text ("Commit to main"), the full label ("##tick"), or "~text" for any visible
// label containing text. "#N" after it picks the Nth match (from 0, in drawing order) and
// "@ row" only takes matches on the same row as the item labelled row. Without #N the match
// in the frontmost window wins.
//
//   open <path>                  open a repository
//   wait                         until no job runs (fails after WAIT_TIMEOUT_MS)
//   frames <n>                   draw n frames
//   click | rclick | dclick | hover <target>
//   type <text>                  type into the focused field ("\n" is not special: use key)
//   key [ctrl+][shift+][alt+]<ImGui key name>   e.g. key ctrl+Enter, key Escape, key F5
//   expect <field> <op> <value>  op: = != ~ (contains) !~ (doesn't contain); see FIELDS
//   expect_item | expect_no_item | expect_checked | expect_unchecked
//       | expect_enabled | expect_disabled <target>
//   git <args>                   run git in the active repository (setup; must succeed)
//   git_may_fail <args>          the same, failure allowed
//   expect_git <args> | <op> <value>   check git's trimmed output
//   write | append <path> <text> write a file, in the repository unless absolute ("quote" a
//                                path with spaces); \n in text and expected values is a newline
//   expect_file <path> <op> <value>  check a file's text (waits for it up to FIND_TIMEOUT_MS)
//   remove <path>                delete a file (in the repository unless absolute)
//   folder_answer <path>         answer the next folder picker with path
//   window maximize | restore | minimize | size <w> <h> | dpi <dpi>
//   expect_window maximized | minimized | normal
//   hittest <x> <y> <area>       what Windows is told is under a client point (negative x
//                                counts from the right edge): client, caption, top, topleft,
//                                topright, min, max, close
//   ncclick <min | max | close>  press and release a title row window button as Windows would
//   ncdouble                     double-click the empty title row (maximize or restore)
//   screenshot <file.bmp>
//   echo <text>                  copy text to the report

constexpr int MAX_LINE = 1024;
constexpr int SETTLE_FRAMES = 5;           // idle frames that end a wait
constexpr ULONGLONG WAIT_TIMEOUT_MS = 60000;
constexpr ULONGLONG FIND_TIMEOUT_MS = 5000; // how long a click waits for its item to appear
constexpr int DPI_DEFAULT = 96;

enum class Step
{
    START,  // first frame of the command
    PRESS,  // mouse moved; press next
    RELEASE,
    PRESS_AGAIN, // double click
    RELEASE_AGAIN,
    KEY_UP,
    DONE,
};

struct Item
{
    ImGuiID id = 0;
    ImRect rect;
    ImGuiWindow* window = nullptr;
    int window_order = 0; // later windows draw on top
    std::string label;
    ImGuiItemStatusFlags status = 0;
    bool is_disabled = false;
    bool is_visible = false;
};

struct Target
{
    std::string label;
    bool is_contains = false;
    int index = -1;      // #N, or -1 for the frontmost match
    std::string row;     // @ row label, or empty
};

struct Driver
{
    bool is_running = false;
    bool is_finished = false;
    std::vector<std::string> lines;
    int line = 0;           // index of the command being played
    Step step = Step::START;
    ULONGLONG step_start = 0;
    int settled_frames = 0;
    int frames_left = 0;
    ImVec2 mouse;
    ImGuiMouseButton button = ImGuiMouseButton_Left;
    ImGuiKey key = ImGuiKey_None;
    bool has_ctrl = false;
    bool has_shift = false;
    bool has_alt = false;
    std::string screenshot_path;
    std::string folder_answer;
    bool has_folder_answer = false;
    std::string report_path;
    std::string report;
    int failures = 0;
    int passes = 0;
};

static Driver driver;
static std::vector<Item> building_items; // this frame, as ImGui adds them
static std::vector<Item> items;          // the last finished frame
static std::unordered_map<ImGuiID, int> building_index;
// The label the current command looks for. Some widgets (combos) never report their label:
// an item whose ID that label hashes to, on the ID stack it was made with, gets it.
static std::string wanted_label;

static std::wstring to_wide(const std::string& text)
{
    int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(size > 0 ? size - 1 : 0, L'\0');
    if (size > 1)
    {
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), size);
    }
    return wide;
}

// -------------------------------------------------------------------------
// ImGui test engine hooks (IMGUI_ENABLE_TEST_ENGINE): record every item's box and label
// -------------------------------------------------------------------------

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb,
    const ImGuiLastItemData* item_data)
{
    if (id == 0)
    {
        return;
    }
    ImGuiWindow* window = ctx->CurrentWindow;
    Item item;
    item.id = id;
    item.rect = bb;
    item.window = window;
    item.is_disabled = item_data != nullptr &&
        (item_data->ItemFlags & ImGuiItemFlags_Disabled) != 0;
    item.is_visible = window != nullptr && window->ClipRect.Overlaps(bb);
    bool has_id_stack = window != nullptr && window->IDStack.Size > 0; // empty for windows
    if (!wanted_label.empty() && has_id_stack && window->GetID(wanted_label.c_str()) == id)
    {
        item.label = wanted_label;
    }
    building_index[id] = (int)building_items.size();
    building_items.push_back(item);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label,
    ImGuiItemStatusFlags flags)
{
    auto found = building_index.find(id);
    if (found == building_index.end() || label == nullptr)
    {
        return;
    }
    Item& item = building_items[found->second];
    item.label = label;
    item.status = flags;
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...)
{
}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID)
{
    return nullptr;
}

// -------------------------------------------------------------------------
// Report
// -------------------------------------------------------------------------

static void report_line(const char* prefix, const std::string& text)
{
    char number[16];
    snprintf(number, sizeof(number), "%4d ", driver.line + 1);
    driver.report += prefix;
    driver.report += number;
    driver.report += text;
    driver.report += "\n";
}

static void write_report()
{
    char summary[96];
    snprintf(summary, sizeof(summary), "%s: %d passed, %d failed\n",
        driver.failures == 0 ? "PASS" : "FAIL", driver.passes, driver.failures);
    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(driver.report_path).c_str(), L"wb") != 0 || file == nullptr)
    {
        LOG_ERROR("driver: could not write report '%s'", driver.report_path.c_str());
        return;
    }
    fputs(driver.report.c_str(), file);
    fputs(summary, file);
    fclose(file);
}

static void finish()
{
    write_report();
    driver.is_running = false;
    driver.is_finished = true;
}

// A failed command ends the script: what follows depends on it.
static void fail(const std::string& reason)
{
    report_line("FAIL ", driver.lines[driver.line] + "  -- " + reason);
    driver.failures++;
    char path[64];
    snprintf(path, sizeof(path), "fail_line%d.bmp", driver.line + 1);
    driver.screenshot_path = driver.report_path + "." + path;
    driver.line = (int)driver.lines.size();
}

static void next_command()
{
    driver.line++;
    driver.step = Step::START;
    driver.step_start = GetTickCount64();
    driver.settled_frames = 0;
}

static void pass()
{
    driver.passes++;
    next_command();
}

// -------------------------------------------------------------------------
// Parsing
// -------------------------------------------------------------------------

static std::string trim(const std::string& text)
{
    size_t start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
    {
        return "";
    }
    size_t end = text.find_last_not_of(" \t\r\n");
    return text.substr(start, end - start + 1);
}

// Split "command rest of line" at the first space.
static void split_command(const std::string& line, std::string& command, std::string& rest)
{
    size_t space = line.find(' ');
    command = space == std::string::npos ? line : line.substr(0, space);
    rest = space == std::string::npos ? "" : trim(line.substr(space + 1));
}

// Split on spaces; double quotes group words.
static std::vector<std::string> split_args(const std::string& text)
{
    std::vector<std::string> args;
    std::string current;
    bool is_quoted = false;
    bool has_arg = false;
    for (char c : text)
    {
        if (c == '"')
        {
            is_quoted = !is_quoted;
            has_arg = true;
        }
        else if (c == ' ' && !is_quoted)
        {
            if (has_arg)
            {
                args.push_back(current);
                current.clear();
                has_arg = false;
            }
        }
        else
        {
            current += c;
            has_arg = true;
        }
    }
    if (has_arg)
    {
        args.push_back(current);
    }
    return args;
}

static std::string unescape(const std::string& text)
{
    std::string result;
    for (size_t i = 0; i < text.size(); i++)
    {
        if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == 'n')
        {
            result += '\n';
            i++;
        }
        else
        {
            result += text[i];
        }
    }
    return result;
}

static Target parse_target(const std::string& text)
{
    Target target;
    std::string label = text;
    size_t at = label.find(" @ ");
    if (at != std::string::npos)
    {
        target.row = trim(label.substr(at + 3));
        label = trim(label.substr(0, at));
    }
    size_t hash = label.rfind(" #");
    if (hash != std::string::npos)
    {
        target.index = atoi(label.c_str() + hash + 2);
        label = trim(label.substr(0, hash));
    }
    if (!label.empty() && label[0] == '~')
    {
        target.is_contains = true;
        label = label.substr(1);
    }
    target.label = label;
    return target;
}

// -------------------------------------------------------------------------
// Finding items
// -------------------------------------------------------------------------

static bool is_label_match(const std::string& full, const std::string& label, bool is_contains)
{
    size_t id_start = full.find("##");
    std::string visible = id_start == std::string::npos ? full : full.substr(0, id_start);
    if (is_contains)
    {
        return visible.find(label) != std::string::npos;
    }
    if (visible == label || full == label)
    {
        return true;
    }
    return label.size() > 2 && label[0] == '#' && label[1] == '#' && full.size() >= label.size() &&
        full.compare(full.size() - label.size(), label.size(), label) == 0;
}

// The matching visible item, or null.
static const Item* find_item(const Target& target)
{
    const Item* row = nullptr;
    if (!target.row.empty())
    {
        Target row_target = parse_target(target.row);
        row = find_item(row_target);
        if (row == nullptr)
        {
            return nullptr;
        }
    }

    const Item* best = nullptr;
    int count = 0;
    for (const Item& item : items)
    {
        if (!item.is_visible || !is_label_match(item.label, target.label, target.is_contains))
        {
            continue;
        }
        if (row != nullptr)
        {
            float middle = (item.rect.Min.y + item.rect.Max.y) * 0.5f;
            if (middle < row->rect.Min.y || middle > row->rect.Max.y)
            {
                continue;
            }
        }
        if (target.index >= 0)
        {
            if (count == target.index)
            {
                return &item;
            }
            count++;
        }
        else if (best == nullptr || item.window_order > best->window_order)
        {
            best = &item;
        }
    }
    return best;
}

// Make this frame's items the ones the script looks at. ImGui's window list holds the drawing
// order of the frame that just ended.
static void finish_item_frame()
{
    ImGuiContext& g = *GImGui;
    std::unordered_map<ImGuiWindow*, int> order;
    for (int i = 0; i < g.Windows.Size; i++)
    {
        order[g.Windows[i]] = i;
    }
    for (Item& item : building_items)
    {
        auto found = order.find(item.window);
        item.window_order = found == order.end() ? -1 : found->second;
        if (item.window != nullptr)
        {
            // Keep only the part inside the window, so the click lands on what shows
            item.rect.ClipWith(item.window->ClipRect);
        }
    }
    items.swap(building_items);
    building_items.clear();
    building_index.clear();
}

// -------------------------------------------------------------------------
// Fields for expect
// -------------------------------------------------------------------------

typedef std::string (*FieldReader)(const AppState& state);

static std::string number_text(size_t number)
{
    return std::to_string(number);
}

static std::string read_branch(const AppState& s) { return s.repo.head.name; }
static std::string read_upstream(const AppState& s) { return s.repo.head.upstream; }
static std::string read_ahead(const AppState& s) { return number_text(s.repo.head.ahead); }
static std::string read_behind(const AppState& s) { return number_text(s.repo.head.behind); }
static std::string read_files(const AppState& s) { return number_text(s.repo.files.size()); }
static std::string read_commits(const AppState& s) { return number_text(s.repo.commits.size()); }
static std::string read_stashes(const AppState& s) { return number_text(s.repo.stashes.size()); }
static std::string read_status(const AppState& s) { return s.status_message; }
static std::string read_details(const AppState& s) { return s.status_details; }
static std::string read_selected(const AppState& s) { return s.selected_file_path; }
static std::string read_summary(const AppState& s) { return s.commit_summary; }
static std::string read_description(const AppState& s) { return s.commit_description; }
static std::string read_repo(const AppState& s) { return s.active_repo_name; }
static std::string read_diff(const AppState& s) { return s.diff.text; }
static std::string read_commit_diff(const AppState& s) { return s.commit_diff.text; }
static std::string read_stash_diff(const AppState& s) { return s.stash_diff.text; }
static std::string read_theme(const AppState& s) { return s.settings.theme; }
static std::string read_recent(const AppState& s) { return number_text(s.recent_repos.size()); }
static std::string read_amend(const AppState& s) { return s.is_amend ? "1" : "0"; }
static std::string read_stash_ref(const AppState& s) { return s.selected_stash_ref; }
static std::string read_commit_file(const AppState& s) { return s.selected_commit_file; }
static std::string read_editor(const AppState& s) { return s.settings.editor_path; }

static std::string read_nav(const AppState& s)
{
    return s.nav_mode == NavMode::CHANGES ? "changes" : "history";
}

static std::string read_commit(const AppState& s)
{
    return s.commit_details.message;
}

static std::string read_remotes(const AppState& s)
{
    return number_text(s.repo.remotes.size());
}

static std::string read_branches(const AppState& s)
{
    std::string names;
    for (const BranchInfo& branch : s.repo.branches)
    {
        names += branch.name + " ";
    }
    return names;
}

static std::string read_operation(const AppState& s)
{
    switch (s.repo.operation)
    {
        case RepoOperation::NONE: return "none";
        case RepoOperation::MERGE: return "merge";
        case RepoOperation::REBASE: return "rebase";
        case RepoOperation::CHERRY_PICK: return "cherry-pick";
        case RepoOperation::REVERT: return "revert";
    }
    return "";
}

static std::string read_autofetch(const AppState& s)
{
    return s.settings.is_auto_fetch_enabled ?
        std::to_string(s.settings.auto_fetch_interval_minutes) : "off";
}

// The open popups, innermost last ("Settings", "##Menu_00", ...)
static std::string read_popups(const AppState&)
{
    ImGuiContext& g = *GImGui;
    std::string names;
    for (int i = 0; i < g.OpenPopupStack.Size; i++)
    {
        ImGuiWindow* window = g.OpenPopupStack[i].Window;
        if (window != nullptr)
        {
            names += window->Name;
            names += " | ";
        }
    }
    return names;
}

static std::string read_ticked(const AppState& s)
{
    int count = 0;
    for (const FileStatus& file : s.repo.files)
    {
        auto found = s.unticked_paths.find(file.path);
        bool is_unticked = found != s.unticked_paths.end() && found->second;
        if (!is_unticked)
        {
            count++;
        }
    }
    return number_text((size_t)count);
}

static std::string read_partial(const AppState& s)
{
    return number_text(s.line_selections.size());
}

struct Field
{
    const char* name;
    FieldReader read;
};

static const Field FIELDS[] = {
    { "branch", read_branch },
    { "upstream", read_upstream },
    { "ahead", read_ahead },
    { "behind", read_behind },
    { "files", read_files },
    { "ticked", read_ticked },
    { "partial", read_partial },
    { "commits", read_commits },
    { "stashes", read_stashes },
    { "branches", read_branches },
    { "remotes", read_remotes },
    { "status", read_status },
    { "details", read_details },
    { "selected", read_selected },
    { "summary", read_summary },
    { "description", read_description },
    { "amend", read_amend },
    { "repo", read_repo },
    { "recent", read_recent },
    { "nav", read_nav },
    { "diff", read_diff },
    { "commit_diff", read_commit_diff },
    { "stash_diff", read_stash_diff },
    { "stash", read_stash_ref },
    { "commit", read_commit },
    { "commit_file", read_commit_file },
    { "operation", read_operation },
    { "theme", read_theme },
    { "editor", read_editor },
    { "autofetch", read_autofetch },
    { "popups", read_popups },
};

// Compare actual with expected by op. Returns false for an unknown op too.
static bool compare(const std::string& actual, const std::string& op,
    const std::string& expected, bool& is_known_op)
{
    is_known_op = true;
    if (op == "=")
    {
        return actual == expected;
    }
    if (op == "!=")
    {
        return actual != expected;
    }
    if (op == "~")
    {
        return actual.find(expected) != std::string::npos;
    }
    if (op == "!~")
    {
        return actual.find(expected) == std::string::npos;
    }
    is_known_op = false;
    return false;
}

static std::string shorten(const std::string& text)
{
    constexpr size_t MAX_SHOWN = 200;
    std::string shown = text.size() > MAX_SHOWN ? text.substr(0, MAX_SHOWN) + "..." : text;
    for (char& c : shown)
    {
        if (c == '\n')
        {
            c = '|';
        }
    }
    return shown;
}

// "<op> <value>": check actual. Reports and returns the outcome.
static bool check_value(const std::string& actual, const std::string& op_and_value)
{
    std::string op;
    std::string expected;
    split_command(op_and_value, op, expected);
    bool is_known_op = false;
    bool is_match = compare(actual, op, unescape(expected), is_known_op);
    if (!is_known_op)
    {
        fail("unknown op '" + op + "'");
        return false;
    }
    if (!is_match)
    {
        fail("actual '" + shorten(actual) + "'");
        return false;
    }
    return true;
}

// -------------------------------------------------------------------------
// Commands
// -------------------------------------------------------------------------

static bool run_git_command(const AppState& state, const std::string& args_text,
    GitResult& result)
{
    std::vector<std::string> args = split_args(args_text);
    return git_run(state.active_repo, args, result);
}

// path inside the repository, or an absolute path ("C:\\...")
static std::string repo_file(const AppState& state, const std::string& path)
{
    bool is_absolute = path.size() > 2 && path[1] == ':';
    return is_absolute ? path : state.active_repo + "\\" + path;
}

// Split "<path> <rest>"; a path with spaces is quoted.
static void split_path(const std::string& line, std::string& path, std::string& rest)
{
    if (!line.empty() && line[0] == '"')
    {
        size_t end = line.find('"', 1);
        path = line.substr(1, end == std::string::npos ? std::string::npos : end - 1);
        rest = end == std::string::npos ? "" : trim(line.substr(end + 1));
        return;
    }
    split_command(line, path, rest);
}

static bool write_repo_file(const AppState& state, const std::string& rest, bool is_append)
{
    std::string path;
    std::string text;
    split_path(rest, path, text);
    std::string full = repo_file(state, path);
    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(full).c_str(), is_append ? L"ab" : L"wb") != 0 ||
        file == nullptr)
    {
        return false;
    }
    std::string content = unescape(text);
    bool is_written = fwrite(content.data(), 1, content.size(), file) == content.size();
    fclose(file);
    return is_written;
}

static bool parse_key(const std::string& text)
{
    driver.has_ctrl = false;
    driver.has_shift = false;
    driver.has_alt = false;
    driver.key = ImGuiKey_None;
    std::string rest = text;
    while (true)
    {
        size_t plus = rest.find('+');
        if (plus == std::string::npos || plus + 1 >= rest.size())
        {
            break;
        }
        std::string mod = rest.substr(0, plus);
        if (_stricmp(mod.c_str(), "ctrl") == 0)
        {
            driver.has_ctrl = true;
        }
        else if (_stricmp(mod.c_str(), "shift") == 0)
        {
            driver.has_shift = true;
        }
        else if (_stricmp(mod.c_str(), "alt") == 0)
        {
            driver.has_alt = true;
        }
        else
        {
            return false;
        }
        rest = rest.substr(plus + 1);
    }
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; key++)
    {
        if (_stricmp(ImGui::GetKeyName((ImGuiKey)key), rest.c_str()) == 0)
        {
            driver.key = (ImGuiKey)key;
            return true;
        }
    }
    return false;
}

static void set_mods(ImGuiIO& io, bool is_down)
{
    if (driver.has_ctrl)
    {
        io.AddKeyEvent(ImGuiMod_Ctrl, is_down);
    }
    if (driver.has_shift)
    {
        io.AddKeyEvent(ImGuiMod_Shift, is_down);
    }
    if (driver.has_alt)
    {
        io.AddKeyEvent(ImGuiMod_Alt, is_down);
    }
}

static bool is_timed_out(ULONGLONG limit)
{
    return GetTickCount64() - driver.step_start > limit;
}

// Mouse commands: move, press, release (twice for a double click), one step per frame so
// ImGui sees hover before the press, as with a real mouse.
static void play_mouse(const std::string& command, const std::string& rest)
{
    ImGuiIO& io = ImGui::GetIO();
    switch (driver.step)
    {
        case Step::START:
        {
            const Item* item = find_item(parse_target(rest));
            if (item == nullptr)
            {
                if (is_timed_out(FIND_TIMEOUT_MS))
                {
                    fail("no such item");
                }
                return;
            }
            if (item->is_disabled)
            {
                fail("item is disabled");
                return;
            }
            driver.mouse = item->rect.GetCenter();
            driver.button = command == "rclick" ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
            io.AddMousePosEvent(driver.mouse.x, driver.mouse.y);
            driver.step = command == "hover" ? Step::DONE : Step::PRESS;
            return;
        }
        case Step::PRESS:
            io.AddMousePosEvent(driver.mouse.x, driver.mouse.y);
            io.AddMouseButtonEvent(driver.button, true);
            driver.step = Step::RELEASE;
            return;
        case Step::RELEASE:
            io.AddMouseButtonEvent(driver.button, false);
            driver.step = command == "dclick" ? Step::PRESS_AGAIN : Step::DONE;
            return;
        case Step::PRESS_AGAIN:
            io.AddMouseButtonEvent(driver.button, true);
            driver.step = Step::RELEASE_AGAIN;
            return;
        case Step::RELEASE_AGAIN:
            io.AddMouseButtonEvent(driver.button, false);
            driver.step = Step::DONE;
            return;
        case Step::KEY_UP:
        case Step::DONE:
            pass();
            return;
    }
}

static void play_key(const std::string& rest)
{
    ImGuiIO& io = ImGui::GetIO();
    if (driver.step == Step::START)
    {
        if (!parse_key(rest))
        {
            fail("unknown key");
            return;
        }
        set_mods(io, true);
        io.AddKeyEvent(driver.key, true);
        driver.step = Step::KEY_UP;
        return;
    }
    if (driver.step == Step::KEY_UP)
    {
        io.AddKeyEvent(driver.key, false);
        set_mods(io, false);
        driver.step = Step::DONE;
        return;
    }
    pass();
}

static void play_item_check(const std::string& command, const std::string& rest)
{
    const Item* item = find_item(parse_target(rest));
    if (command == "expect_no_item")
    {
        if (item == nullptr)
        {
            pass();
        }
        else
        {
            fail("item is there");
        }
        return;
    }
    if (item == nullptr)
    {
        if (is_timed_out(FIND_TIMEOUT_MS))
        {
            fail("no such item");
        }
        return;
    }
    bool is_checked = (item->status & ImGuiItemStatusFlags_Checked) != 0;
    bool is_ok = true;
    if (command == "expect_checked")
    {
        is_ok = is_checked;
    }
    else if (command == "expect_unchecked")
    {
        is_ok = !is_checked;
    }
    else if (command == "expect_enabled")
    {
        is_ok = !item->is_disabled;
    }
    else if (command == "expect_disabled")
    {
        is_ok = item->is_disabled;
    }
    if (is_ok)
    {
        pass();
    }
    else
    {
        fail(command == "expect_checked" || command == "expect_unchecked" ?
            (is_checked ? "checked" : "unchecked") :
            (item->is_disabled ? "disabled" : "enabled"));
    }
}

static void play_expect(const AppState& state, const std::string& rest)
{
    std::string name;
    std::string op_and_value;
    split_command(rest, name, op_and_value);
    for (const Field& field : FIELDS)
    {
        if (name == field.name)
        {
            if (check_value(field.read(state), op_and_value))
            {
                pass();
            }
            return;
        }
    }
    fail("unknown field");
}

static void play_wait(const AppState& state)
{
    bool is_idle = !state.is_busy && state.requests.empty();
    driver.settled_frames = is_idle ? driver.settled_frames + 1 : 0;
    if (driver.settled_frames >= SETTLE_FRAMES)
    {
        pass();
    }
    else if (is_timed_out(WAIT_TIMEOUT_MS))
    {
        fail("still busy: " + state.busy_label);
    }
}

static void play_window(HWND hwnd, const std::string& rest)
{
    std::vector<std::string> args = split_args(rest);
    if (args.empty())
    {
        fail("missing window action");
        return;
    }
    if (args[0] == "maximize")
    {
        ShowWindow(hwnd, SW_MAXIMIZE);
    }
    else if (args[0] == "restore")
    {
        ShowWindow(hwnd, SW_RESTORE);
    }
    else if (args[0] == "minimize")
    {
        ShowWindow(hwnd, SW_MINIMIZE);
    }
    else if (args[0] == "size" && args.size() == 3)
    {
        SetWindowPos(hwnd, nullptr, 0, 0, atoi(args[1].c_str()), atoi(args[2].c_str()),
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else if (args[0] == "dpi" && args.size() == 2)
    {
        // What Windows sends when the window moves to a monitor with another scale
        int dpi = atoi(args[1].c_str());
        RECT rect;
        GetWindowRect(hwnd, &rect);
        int width = MulDiv(rect.right - rect.left, dpi, (int)GetDpiForWindow(hwnd));
        int height = MulDiv(rect.bottom - rect.top, dpi, (int)GetDpiForWindow(hwnd));
        RECT suggested = { rect.left, rect.top, rect.left + width, rect.top + height };
        SendMessageW(hwnd, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&suggested);
    }
    else
    {
        fail("unknown window action");
        return;
    }
    pass();
}

struct HitArea
{
    const char* name;
    LRESULT code;
};

static const HitArea HIT_AREAS[] = {
    { "client", HTCLIENT },
    { "caption", HTCAPTION },
    { "top", HTTOP },
    { "topleft", HTTOPLEFT },
    { "topright", HTTOPRIGHT },
    { "left", HTLEFT },
    { "right", HTRIGHT },
    { "min", HTMINBUTTON },
    { "max", HTMAXBUTTON },
    { "close", HTCLOSE },
};

static const char* hit_area_name(LRESULT code)
{
    for (const HitArea& area : HIT_AREAS)
    {
        if (area.code == code)
        {
            return area.name;
        }
    }
    return "other";
}

// The screen point for a client point; a negative x counts from the right edge.
static LPARAM screen_point(HWND hwnd, int x, int y)
{
    RECT client;
    GetClientRect(hwnd, &client);
    POINT point = { x < 0 ? client.right + x : x, y };
    ClientToScreen(hwnd, &point);
    return MAKELPARAM((short)point.x, (short)point.y);
}

static void play_hittest(HWND hwnd, const std::string& rest)
{
    std::vector<std::string> args = split_args(rest);
    if (args.size() != 3)
    {
        fail("hittest needs <x> <y> <area>");
        return;
    }
    LPARAM point = screen_point(hwnd, atoi(args[0].c_str()), atoi(args[1].c_str()));
    LRESULT hit = SendMessageW(hwnd, WM_NCHITTEST, 0, point);
    if (args[2] == hit_area_name(hit))
    {
        pass();
    }
    else
    {
        fail(std::string("got ") + hit_area_name(hit));
    }
}

// Find the button by hit testing along the title row from the right, then send what Windows
// sends for a click on it.
static void play_ncclick(HWND hwnd, const std::string& rest)
{
    LRESULT wanted = HTNOWHERE;
    for (const HitArea& area : HIT_AREAS)
    {
        if (rest == area.name)
        {
            wanted = area.code;
        }
    }
    constexpr int ROW_Y = 12;
    constexpr int STEP = 4;
    constexpr int SEARCH_WIDTH = 400;
    for (int x = -STEP; x > -SEARCH_WIDTH; x -= STEP)
    {
        LPARAM point = screen_point(hwnd, x, ROW_Y);
        if (SendMessageW(hwnd, WM_NCHITTEST, 0, point) == wanted)
        {
            SendMessageW(hwnd, WM_NCMOUSEMOVE, (WPARAM)wanted, point);
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, (WPARAM)wanted, point);
            SendMessageW(hwnd, WM_NCLBUTTONUP, (WPARAM)wanted, point);
            pass();
            return;
        }
    }
    fail("no such button in the title row");
}

// Double-click the title row just left of the window buttons.
static void play_ncdouble(HWND hwnd)
{
    constexpr int ROW_Y = 12;
    constexpr int STEP = 4;
    constexpr int SEARCH_WIDTH = 600;
    for (int x = -STEP; x > -SEARCH_WIDTH; x -= STEP)
    {
        LPARAM point = screen_point(hwnd, x, ROW_Y);
        if (SendMessageW(hwnd, WM_NCHITTEST, 0, point) == HTCAPTION)
        {
            // What DefWindowProc does with a caption double-click
            SendMessageW(hwnd, WM_NCLBUTTONDBLCLK, HTCAPTION, point);
            pass();
            return;
        }
    }
    fail("no caption in the title row");
}

// Read a whole file as text. Returns false if it can't be opened.
static bool read_text_file(const std::string& path, std::string& text)
{
    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(path).c_str(), L"rb") != 0 || file == nullptr)
    {
        return false;
    }
    char buffer[MAX_LINE];
    size_t count = 0;
    text.clear();
    while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0)
    {
        text.append(buffer, count);
    }
    fclose(file);
    return true;
}

// The file may be written by another process a moment later: retry until it matches.
static void play_expect_file(const AppState& state, const std::string& rest)
{
    std::string path;
    std::string op_and_value;
    split_path(rest, path, op_and_value);
    std::string text;
    bool has_file = read_text_file(repo_file(state, path), text);
    std::string op;
    std::string expected;
    split_command(op_and_value, op, expected);
    bool is_known_op = false;
    if (has_file && compare(trim(text), op, unescape(expected), is_known_op))
    {
        pass();
    }
    else if (has_file && !is_known_op)
    {
        fail("unknown op '" + op + "'");
    }
    else if (is_timed_out(FIND_TIMEOUT_MS))
    {
        fail(has_file ? "actual '" + shorten(trim(text)) + "'" : "no such file");
    }
}

static void play_expect_window(HWND hwnd, const std::string& rest)
{
    const char* actual = IsIconic(hwnd) ? "minimized" : IsZoomed(hwnd) ? "maximized" : "normal";
    if (rest == actual)
    {
        pass();
    }
    else
    {
        fail(std::string("window is ") + actual);
    }
}

static void play_command(AppState& state, HWND hwnd)
{
    std::string line = driver.lines[driver.line];
    std::string command;
    std::string rest;
    split_command(line, command, rest);

    if (command == "click" || command == "rclick" || command == "dclick" ||
        command == "hover")
    {
        play_mouse(command, rest);
    }
    else if (command == "key")
    {
        play_key(rest);
    }
    else if (command == "type")
    {
        ImGui::GetIO().AddInputCharactersUTF8(rest.c_str());
        pass();
    }
    else if (command == "wait")
    {
        play_wait(state);
    }
    else if (command == "frames")
    {
        if (driver.step == Step::START)
        {
            driver.frames_left = atoi(rest.c_str());
            driver.step = Step::DONE;
        }
        if (--driver.frames_left <= 0)
        {
            pass();
        }
    }
    else if (command == "open")
    {
        Request request;
        request.kind = RequestKind::SWITCH_REPO;
        request.text = rest;
        state.requests.push_back(request);
        pass();
    }
    else if (command == "expect")
    {
        play_expect(state, rest);
    }
    else if (command.rfind("expect_", 0) == 0 && command != "expect_git" &&
        command != "expect_window" && command != "expect_file")
    {
        play_item_check(command, rest);
    }
    else if (command == "git" || command == "git_may_fail")
    {
        GitResult result;
        if (run_git_command(state, rest, result) || command == "git_may_fail")
        {
            pass();
        }
        else
        {
            fail("git failed: " + shorten(result.error_output + result.output));
        }
    }
    else if (command == "expect_git")
    {
        size_t bar = rest.find(" | ");
        if (bar == std::string::npos)
        {
            fail("expect_git needs ' | <op> <value>'");
            return;
        }
        GitResult result;
        run_git_command(state, rest.substr(0, bar), result);
        if (check_value(trim(result.output), trim(rest.substr(bar + 3))))
        {
            pass();
        }
    }
    else if (command == "write" || command == "append")
    {
        if (write_repo_file(state, rest, command == "append"))
        {
            pass();
        }
        else
        {
            fail("could not write the file");
        }
    }
    else if (command == "remove")
    {
        std::string path;
        std::string unused;
        split_path(rest, path, unused);
        if (DeleteFileW(to_wide(repo_file(state, path)).c_str()))
        {
            pass();
        }
        else
        {
            fail("could not delete the file");
        }
    }
    else if (command == "folder_answer")
    {
        driver.folder_answer = rest;
        driver.has_folder_answer = true;
        pass();
    }
    else if (command == "window")
    {
        play_window(hwnd, rest);
    }
    else if (command == "expect_file")
    {
        play_expect_file(state, rest);
    }
    else if (command == "expect_window")
    {
        play_expect_window(hwnd, rest);
    }
    else if (command == "hittest")
    {
        play_hittest(hwnd, rest);
    }
    else if (command == "ncclick")
    {
        play_ncclick(hwnd, rest);
    }
    else if (command == "ncdouble")
    {
        play_ncdouble(hwnd);
    }
    else if (command == "screenshot")
    {
        driver.screenshot_path = rest;
        pass();
    }
    else if (command == "echo")
    {
        report_line("     ", rest);
        pass();
    }
    else
    {
        fail("unknown command");
    }
}

// -------------------------------------------------------------------------
// Public
// -------------------------------------------------------------------------

bool driver_start(const std::string& script_path, const std::string& report_path)
{
    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(script_path).c_str(), L"rb") != 0 || file == nullptr)
    {
        return false;
    }
    char buffer[MAX_LINE];
    while (fgets(buffer, sizeof(buffer), file) != nullptr)
    {
        std::string line = trim(buffer);
        if (line.empty() || line[0] == '#')
        {
            line.clear(); // keep the numbering: reports name script lines
        }
        driver.lines.push_back(line);
    }
    fclose(file);
    driver.report_path = report_path;
    driver.is_running = true;
    driver.step_start = GetTickCount64();
    GImGui->TestEngineHookItems = true;
    return true;
}

bool driver_is_running()
{
    return driver.is_running;
}

void driver_before_frame(AppState& state, void* hwnd)
{
    if (!driver.is_running)
    {
        return;
    }
    finish_item_frame();
    // A real mouse or the backend's cursor polling mustn't move the driver's pointer
    ImGuiIO& io = ImGui::GetIO();
    io.AddFocusEvent(true);
    if (driver.step != Step::START)
    {
        io.AddMousePosEvent(driver.mouse.x, driver.mouse.y);
    }

    // Skip blank lines; play one command step per frame
    while (driver.line < (int)driver.lines.size() && driver.lines[driver.line].empty())
    {
        driver.line++;
    }
    if (driver.line >= (int)driver.lines.size())
    {
        if (driver.failures > 0)
        {
            driver.report += "     status: " + state.status_message + "\n";
            driver.report += "     popups: " + read_popups(state) + "\n";
        }
        finish();
        return;
    }
    std::string command;
    std::string rest;
    split_command(driver.lines[driver.line], command, rest);
    Target target = parse_target(rest);
    wanted_label = target.is_contains ? "" : target.label;
    play_command(state, (HWND)hwnd);
}

std::string driver_take_screenshot_path()
{
    std::string path;
    path.swap(driver.screenshot_path);
    return path;
}

bool driver_take_folder_answer(std::string& folder)
{
    if (!driver.has_folder_answer)
    {
        return false;
    }
    folder = driver.folder_answer;
    driver.has_folder_answer = false;
    return true;
}

bool driver_is_finished()
{
    return driver.is_finished;
}

void driver_on_quit()
{
    if (!driver.is_running)
    {
        return;
    }
    while (driver.line < (int)driver.lines.size() && driver.lines[driver.line].empty())
    {
        driver.line++;
    }
    if (driver.line < (int)driver.lines.size())
    {
        report_line("FAIL ", driver.lines[driver.line] + "  -- the app quit first");
        driver.failures++;
    }
    finish();
}

#endif
