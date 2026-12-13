#pragma once

#include <string>
#include <unordered_map>
#include <vector>

constexpr int COMMIT_SUMMARY_SIZE = 256;
constexpr int COMMIT_DESCRIPTION_SIZE = 16384;
constexpr int FILE_FILTER_SIZE = 256;

enum class NavMode
{
    CHANGES,
    HISTORY,
};

enum class BranchLocation
{
    LOCAL,
    REMOTE,
    LOCAL_AND_REMOTE,
};

struct BranchInfo
{
    std::string name;
    std::string upstream; // e.g. "origin/main"; empty when the branch has none
    BranchLocation location = BranchLocation::LOCAL;
    bool is_current = false;
};

// The checked-out branch and how it compares with its upstream.
struct BranchStatus
{
    std::string name;     // empty on detached HEAD
    std::string upstream; // empty when the branch has no upstream
    int ahead = 0;        // commits on the branch that the upstream doesn't have
    int behind = 0;       // commits on the upstream that the branch doesn't have
};

struct FileStatus
{
    std::string path;
    std::string old_path; // non-empty only for renames and copies
    char index_status = ' ';    // porcelain X: staged state
    char worktree_status = ' '; // porcelain Y: working tree state
    bool is_conflicted = false; // unmerged: a merge, rebase or stash pop left conflicts
};

enum class DiffLineKind
{
    ADDED,
    REMOVED,
    HUNK,
    HEADER,  // "diff --git", "index", "---"/"+++", "Binary files"
    CONTEXT,
};

// One line of a diff, as a range into the diff text. Parsed once when the diff loads.
struct DiffLine
{
    int start = 0;
    int length = 0;
    DiffLineKind kind = DiffLineKind::CONTEXT;
};

struct CommitInfo
{
    std::string hash;      // short hash
    std::string full_hash;
    std::string author;
    std::string date;      // relative, e.g. "3 hours ago"
    std::string subject;   // first line of the message
    std::vector<std::string> parents; // full hashes; two or more for a merge
};

// The history graph (see graph.hpp). Each commit's row holds the lines that cross it, as
// lanes: columns, counted from the left.
constexpr int GRAPH_COLOR_COUNT = 5; // colours cycle through the theme's graph colours

// A line inside one row: in its upper half, from the row's top edge to the middle (where the
// commit's dot is), or in its lower half, from the middle to the bottom edge.
struct GraphEdge
{
    short from_lane = 0; // at the top of its half
    short to_lane = 0;   // at the bottom of its half
    unsigned char color = 0;
    bool is_lower = false;
};

struct GraphRow
{
    short lane = 0; // where the commit's dot is
    unsigned char color = 0;
    std::vector<GraphEdge> edges;
};

struct StashInfo
{
    std::string ref;     // "stash@{0}"
    std::string subject; // "On main: message" or "WIP on main: abc123 subject"
    std::string branch;  // branch it was made on, parsed from the subject
};

// Everything shown for one commit in History. files use index_status for the change letter.
struct CommitDetails
{
    std::string full_hash;
    std::string author;
    std::string email;
    std::string date;    // absolute, "2026-10-17 14:30"
    std::string message; // full message
    std::vector<FileStatus> files;
};

constexpr int AUTO_FETCH_MIN_MINUTES = 1;
constexpr int AUTO_FETCH_MAX_MINUTES = 120;

struct AppSettings
{
    std::string git_path;
    std::string default_open_directory;
    bool is_auto_fetch_enabled = false;
    int auto_fetch_interval_minutes = 15;
    std::string theme = "matsuri"; // a key from theme.cpp; unknown keys fall back to Matsuri
    std::string editor_path;       // empty: open files with their default app
    bool is_discard_confirmed = true;
    bool is_stash_drop_confirmed = true;
};

// A loaded diff, split into lines for drawing.
struct DiffView
{
    std::string text;
    std::vector<DiffLine> lines;
    int max_columns = 0;             // widest line, for the horizontal scroll range
    bool is_large_confirmed = false; // user chose to show a diff over the size limit
    bool is_binary = false;          // "Binary files ... differ" and no hunks
    bool is_whole_file = false;      // new, deleted, renamed, copied or binary: no line picking
    bool has_changes = false;        // any added or removed line
};

// A multi-step Git operation that stopped half way (usually on conflicts) and waits to be
// continued or aborted.
enum class RepoOperation
{
    NONE,
    MERGE,
    REBASE,
    CHERRY_PICK,
    REVERT,
};

// Everything Git reported for the active repository on the last refresh. Only applying a
// job result writes this; it is replaced wholesale, never edited in place.
struct RepoSnapshot
{
    BranchStatus head;
    std::vector<BranchInfo> branches;
    std::vector<FileStatus> files;
    std::vector<CommitInfo> commits;
    std::vector<GraphRow> graph; // one row per commit
    int graph_lanes = 0;         // the most lanes any row uses
    std::vector<StashInfo> stashes;
    std::vector<std::string> remotes;
    RepoOperation operation = RepoOperation::NONE;
};

// What the GUI asks for. main.cpp turns requests into jobs, dialogs or shell actions after
// the frame is presented; the GUI never runs Git itself.
enum class RequestKind
{
    OPEN_REPO_DIALOG,
    SWITCH_REPO,      // text: repository path
    OPEN_IN_EXPLORER,
    OPEN_IN_TERMINAL,
    REFRESH,
    LOAD_DIFF,        // text: file path
    LOAD_COMMIT,      // uses selected_commit_hash
    LOAD_COMMIT_DIFF, // uses selected_commit_hash and selected_commit_file
    LOAD_LAST_COMMIT, // fills the commit text from the last commit, for amending
    COMMIT,           // uses the ticked files and commit text in AppState
    CHECKOUT_BRANCH,  // text: branch name, flag: is a remote branch
    CREATE_BRANCH,    // text: branch name
    DELETE_BRANCH,    // text: branch name
    DISCARD,          // text: file path; empty discards every change
    SHOW_IN_EXPLORER, // text: file path inside the repository
    STASH,            // stash every change
    STASH_AND_CHECKOUT, // text: branch name, flag: is a remote branch
    STASH_POP,        // text: stash ref
    STASH_DROP,       // text: stash ref
    LOAD_STASH_DIFF,  // uses selected_stash_ref
    SAVE_SETTINGS,
    EXIT,
    FETCH,            // text: remote
    PULL,             // text: remote
    PUSH,             // text: remote, text2: upstream branch without the remote
    PUBLISH,          // text: remote, text2: branch
    CANCEL_SYNC,      // stop the running fetch, pull, push or publish
    REMOVE_RECENT_REPO, // text: repository path to drop from the recent list
    OPEN_IN_EDITOR,   // text: file path in the repository; empty opens the repository folder
    MARK_RESOLVED,    // text: conflicted file path
    CONTINUE_OPERATION, // continue the merge, rebase, cherry-pick or revert in progress
    ABORT_OPERATION,  // abort it
    PICK_CLONE_FOLDER, // text: folder to start in; the choice lands in picked_clone_folder
    CLONE,            // text: URL, text2: folder to create
};

struct Request
{
    RequestKind kind = RequestKind::REFRESH;
    std::string text;
    std::string text2;
    bool flag = false;
};

// Minimize, maximize (or restore) and close, drawn by the GUI at the right of the title row.
enum class WindowButton
{
    NONE,
    MINIMIZE,
    MAXIMIZE,
    CLOSE,
};

constexpr int WINDOW_BUTTON_COUNT = 3;

// The title row: the menu bar, drawn where Windows' title bar was. main.cpp sets the window's
// side before each frame; the GUI writes the layout, in client pixels, for main.cpp's hit tests.
struct TitleBar
{
    void* icon_texture = nullptr; // the app icon as an ImTextureID, or null
    bool is_maximized = false;
    WindowButton hovered = WindowButton::NONE;

    float height = 0.0f;
    float menus_end = 0.0f; // the icon and the menus end here; the rest drags the window
    float buttons_start = 0.0f;
    float button_width = 0.0f;
};

// The changed lines left out of a partially ticked file, made on one version of its diff: a
// different diff (the file changed again) drops it.
struct LineSelection
{
    std::string diff_text;
    std::vector<char> is_excluded; // one per diff line; only added and removed lines count
};

struct AppState
{
    // Active repository (written by main.cpp when an open-repository job succeeds)
    std::string active_repo;
    std::string active_repo_name;
    int repo_generation = 0; // bumped on every switch; results for older generations are dropped
    std::vector<std::string> recent_repos;
    std::vector<std::string> recent_repo_problems; // per recent repo: empty, or what's wrong
    std::string restore_repo; // last active repository from settings, until it reopens or fails
    RepoSnapshot repo;

    // Next commit (written by the GUI; cleared on repository switch)
    std::unordered_map<std::string, bool> unticked_paths; // files left out; new files start ticked
    std::unordered_map<std::string, LineSelection> line_selections; // partially ticked files
    char commit_summary[COMMIT_SUMMARY_SIZE] = {};
    char commit_description[COMMIT_DESCRIPTION_SIZE] = {};
    bool is_amend = false;               // the next commit replaces the last one
    bool is_last_commit_pushed = false;  // amending it would rewrite published history

    // View
    NavMode nav_mode = NavMode::CHANGES;
    char file_filter[FILE_FILTER_SIZE] = {}; // case-insensitive path filter for the file list
    std::string selected_file_path; // empty when no file is selected
    DiffView diff;                  // diff of selected_file_path, once loaded
    std::string selected_stash_ref; // the "Stashed changes" row, when selected instead of a file
    DiffView stash_diff;

    // History view
    std::string selected_commit_hash; // full hash; empty when no commit is selected
    CommitDetails commit_details;     // of selected_commit_hash, once loaded
    std::string selected_commit_file; // path of the file shown from the commit
    DiffView commit_diff;             // that file's diff in the commit
    float left_column_width = 280.0f; // unscaled; persisted

    // Background work (refreshed from the jobs module every frame)
    bool is_busy = false;            // a job is queued or running
    bool is_mutation_running = false; // a job that changes the repository is queued or running
    bool is_network_running = false;  // a fetch, pull, push or publish is running (cancellable)
    std::string busy_label;          // what the running job is doing, for the GUI

    // Settings (persisted)
    AppSettings settings;

    // Git
    bool is_git_checked = false; // the startup check for git has finished
    bool is_git_found = false;
    std::string git_executable;

    // Requests from the GUI, handled in main.cpp after the frame is presented
    std::vector<Request> requests;

    // Modal open requests (set by the GUI, cleared once the popup is opened)
    bool is_new_branch_modal_requested = false;
    bool is_delete_branch_modal_requested = false;
    bool is_about_modal_requested = false;
    bool is_settings_modal_requested = false;
    bool is_clone_modal_requested = false;
    std::string picked_clone_folder; // set by main.cpp after PICK_CLONE_FOLDER, taken by the GUI

    // Last error shown to the user; empty when there is nothing to show. status_details holds
    // Git's own output behind it, for the Details toggle (empty when there is none).
    std::string status_message;
    std::string status_details;

    TitleBar title_bar;
};
