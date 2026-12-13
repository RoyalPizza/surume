// Tests for git.cpp and persistence.cpp against throwaway repositories. Run: build.bat test
#include "git.hpp"
#include "graph.hpp"
#include "model.hpp"
#include "persistence.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <vector>

constexpr int WIDE_PATH_SIZE = MAX_PATH * 2;

// Non-ASCII and spaces on purpose: every path the tests use goes through this folder
constexpr const char* TEST_FOLDER_NAME = "surume tests \xC3\xAB\xE6\x97\xA5"; // "ë日"

static int failure_count = 0;
static int check_count = 0;

static void check(bool is_ok, const char* description)
{
    ++check_count;
    printf("%s  %s\n", is_ok ? "PASS" : "FAIL", description);
    if (!is_ok)
    {
        ++failure_count;
    }
}

static void check_equal(const std::string& actual, const std::string& expected,
    const char* description)
{
    check(actual == expected, description);
    if (actual != expected)
    {
        printf("      got:      [%s]\n      expected: [%s]\n", actual.c_str(), expected.c_str());
    }
}

static std::vector<wchar_t> to_wide(const std::string& text)
{
    std::vector<wchar_t> wide(WIDE_PATH_SIZE, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), WIDE_PATH_SIZE);
    return wide;
}

static std::string to_utf8(const wchar_t* text)
{
    char utf8[WIDE_PATH_SIZE * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), nullptr, nullptr);
    return utf8;
}

static void write_file(const std::string& path, const char* text)
{
    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(path).data(), L"wb") != 0 || file == nullptr)
    {
        printf("      could not write %s\n", path.c_str());
        return;
    }
    fputs(text, file);
    fclose(file);
}

static void make_directory(const std::string& path)
{
    CreateDirectoryW(to_wide(path).data(), nullptr);
}

// Delete a folder tree. SHFileOperation needs a double-null-terminated path.
static void delete_tree(const std::string& path)
{
    std::vector<wchar_t> from = to_wide(path);
    from.push_back(L'\0');
    SHFILEOPSTRUCTW operation = {};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.data();
    operation.fFlags = FOF_NO_UI;
    SHFileOperationW(&operation);
}

// Long-form temp folder; GetTempPath can return 8.3 names like ROYALP~1.
static std::string temp_root()
{
    wchar_t short_path[MAX_PATH] = {};
    wchar_t long_path[WIDE_PATH_SIZE] = {};
    GetTempPathW(MAX_PATH, short_path);
    if (GetLongPathNameW(short_path, long_path, WIDE_PATH_SIZE) == 0)
    {
        return to_utf8(short_path);
    }
    return to_utf8(long_path);
}

static void run(const std::string& repo, const std::vector<std::string>& args)
{
    GitResult result;
    if (!git_run(repo, args, result))
    {
        printf("      setup command failed: git %s: %s\n", args[0].c_str(),
            result.error_output.c_str());
    }
}

static std::string create_repo(const std::string& root, const char* name)
{
    std::string repo = root + "\\" + name;
    make_directory(repo);
    run(repo, { "init", "-q", "-b", "main" });
    run(repo, { "config", "user.name", "Test" });
    run(repo, { "config", "user.email", "test@example.com" });
    run(repo, { "config", "commit.gpgsign", "false" });
    return repo;
}

static const FileStatus* find_file(const std::vector<FileStatus>& files, const std::string& path)
{
    for (const FileStatus& file : files)
    {
        if (file.path == path)
        {
            return &file;
        }
    }
    return nullptr;
}

// -------------------------------------------------------------------------

static void test_repo_root(const std::string& root)
{
    std::string repo = create_repo(root, "root check");
    std::string found_root;
    check(git_get_repo_root(repo, found_root), "repo root accepted for non-ASCII path, spaces");
    check_equal(found_root, repo, "repo root is returned with backslashes");

    std::string sub = repo + "\\sub";
    make_directory(sub);
    check(!git_get_repo_root(sub, found_root), "subfolder of a repo is rejected");
    check(!git_get_repo_root(root, found_root), "folder outside any repo is rejected");

    // 8.3 short names exist only if the volume generates them
    wchar_t short_path[WIDE_PATH_SIZE] = {};
    GetShortPathNameW(to_wide(repo).data(), short_path, WIDE_PATH_SIZE);
    std::string short_repo = to_utf8(short_path);
    if (short_repo.empty() || short_repo == repo)
    {
        printf("SKIP  8.3 short path (volume has no short names)\n");
        return;
    }
    check(git_get_repo_root(short_repo, found_root), "repo opened by its 8.3 short path");
}

static void test_commit_message(const std::string& root)
{
    std::string repo = create_repo(root, "commit message");
    write_file(repo + "\\a.txt", "one\n");
    run(repo, { "add", "." });

    // Summary ends in a backslash; description has \" and quotes, non-ASCII and an emoji
    std::string summary = "caf\xC3\xA9 \xE2\x80\x94 fix C:\\dir\\";
    std::string description = "say \\\"hi\\\" and \"bye\" \xF0\x9F\x90\x99";
    GitResult result;
    check(git_commit(repo, summary, description, result), "commit with tricky message succeeds");

    git_run(repo, { "log", "-1", "--format=%B" }, result);
    check_equal(result.output, summary + "\n\n" + description + "\n\n",
        "commit message round-trips exactly");

    check(git_run(repo, { "commit", "--allow-empty", "--allow-empty-message", "-q", "-m", "" },
        result), "empty argument is passed through, not dropped");
}

static void test_status(const std::string& root)
{
    std::string repo = create_repo(root, "status");
    write_file(repo + "\\a.txt", "one\n");
    write_file(repo + "\\keep.txt", "keep\n");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "init" });

    run(repo, { "mv", "a.txt", "b.txt" });
    write_file(repo + "\\keep.txt", "changed\n");
    std::string odd_name = "my file \xC3\xA9 'q'.txt";
    write_file(repo + "\\" + odd_name, "x\n");

    std::vector<FileStatus> files;
    check(git_get_status(repo, files), "status succeeds");
    check(files.size() == 3, "status lists 3 entries");

    const FileStatus* renamed = find_file(files, "b.txt");
    check(renamed != nullptr && renamed->index_status == 'R' && renamed->old_path == "a.txt",
        "rename parsed as path=new, old_path=old");

    const FileStatus* modified = find_file(files, "keep.txt");
    check(modified != nullptr && modified->worktree_status == 'M', "modified file parsed");

    const FileStatus* untracked = find_file(files, odd_name);
    check(untracked != nullptr && untracked->index_status == '?',
        "non-ASCII name with spaces and quotes comes back unescaped");

    std::string diff;
    check(untracked != nullptr && git_get_diff(repo, *untracked, diff) &&
        diff.find("+x") != std::string::npos, "diff works for the untracked odd name");
}

static void test_branches_and_log(const std::string& root)
{
    std::string repo = create_repo(root, "branches");
    write_file(repo + "\\a.txt", "one\n");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "first" });
    write_file(repo + "\\a.txt", "two\n");
    run(repo, { "commit", "-q", "-am", "second | with bar" });

    GitResult result;
    check(git_create_branch(repo, "feature/x", result), "create branch");

    std::string branch;
    check(git_get_current_branch(repo, branch), "current branch read");
    check_equal(branch, "feature/x", "new branch is checked out");

    std::vector<BranchInfo> branches;
    check(git_get_branches(repo, branches), "branch list succeeds");
    bool has_main = false;
    bool is_feature_current = false;
    for (const BranchInfo& info : branches)
    {
        has_main = has_main || info.name == "main";
        is_feature_current = is_feature_current || (info.name == "feature/x" && info.is_current);
    }
    check(branches.size() == 2 && has_main && is_feature_current,
        "branch list has main and current feature/x");

    std::vector<CommitInfo> commits;
    check(git_get_log(repo, commits), "log succeeds");
    check(commits.size() == 2, "log has 2 commits");
    check(!commits.empty() && commits[0].subject == "second | with bar",
        "log subject with a bar parsed, newest first");

    check(git_checkout_branch(repo, "main", false, result), "checkout main");
    check(git_delete_branch(repo, "feature/x", result), "delete merged branch");

    // A branch named like a tracked file must switch branches, not restore the file
    check(git_create_branch(repo, "a.txt", result), "create branch named like a file");
    check(git_checkout_branch(repo, "main", false, result) &&
        git_checkout_branch(repo, "a.txt", false, result) &&
        git_get_current_branch(repo, branch) && branch == "a.txt",
        "switch to a branch named like a file");
}

static void commit_file(const std::string& repo, const char* text, const char* message)
{
    write_file(repo + "\\a.txt", text);
    run(repo, { "add", "a.txt" });
    run(repo, { "commit", "-q", "-m", message });
}

static void test_ahead_behind(const std::string& root)
{
    std::string remote = root + "\\remote.git";
    make_directory(remote);
    run(remote, { "init", "-q", "--bare", "-b", "main" });

    std::string repo = create_repo(root, "ahead behind");
    commit_file(repo, "1\n", "one");
    commit_file(repo, "2\n", "two");
    run(repo, { "remote", "add", "origin", remote });
    run(repo, { "push", "-q", "-u", "origin", "main" });

    BranchStatus branch;
    std::vector<FileStatus> files;
    check(git_get_status(repo, branch, files), "status with branch info succeeds");
    check(branch.name == "main" && branch.upstream == "origin/main", "branch and upstream read");
    check(branch.ahead == 0 && branch.behind == 0, "even with upstream after push");

    // Local drops "two" and adds "three": one ahead, one behind
    run(repo, { "reset", "-q", "--hard", "HEAD~1" });
    commit_file(repo, "3\n", "three");
    check(git_get_status(repo, branch, files) && branch.ahead == 1 && branch.behind == 1,
        "1 ahead and 1 behind after diverging");

    run(repo, { "switch", "-q", "--detach" });
    check(git_get_status(repo, branch, files) && branch.name.empty(), "detached HEAD has no name");
}

static bool file_exists(const std::string& path);

// Fetch, pull, push and publish against a bare repository, and picking the remote.
static void test_sync(const std::string& root)
{
    std::string remote = root + "\\sync remote.git";
    make_directory(remote);
    run(remote, { "init", "-q", "--bare", "-b", "main" });

    std::string repo = create_repo(root, "sync one");
    commit_file(repo, "1\n", "one");
    run(repo, { "remote", "add", "origin", remote });

    RepoSnapshot snapshot;
    std::string picked;
    std::string upstream_branch;
    check(git_load_snapshot(repo, snapshot) && snapshot.remotes.size() == 1 &&
        snapshot.remotes[0] == "origin", "remotes are listed");
    check(git_pick_remote(snapshot, picked, upstream_branch) && picked == "origin" &&
        upstream_branch.empty(), "origin is picked for a branch without an upstream");

    long cancel = 0;
    GitResult result;
    check(git_publish(repo, "origin", "main", result, &cancel), "publish succeeds");
    git_load_snapshot(repo, snapshot);
    check(snapshot.head.upstream == "origin/main", "publish sets the upstream");
    check(git_pick_remote(snapshot, picked, upstream_branch) && picked == "origin" &&
        upstream_branch == "main", "the upstream's remote and branch are picked");

    // A second clone pushes; the first fetches, sees it's behind, and pulls
    std::string other = root + "\\sync two";
    run(root, { "clone", "-q", remote, other });
    run(other, { "config", "user.name", "Test" });
    run(other, { "config", "user.email", "test@example.com" });
    run(other, { "config", "commit.gpgsign", "false" });
    commit_file(other, "2\n", "two");
    check(git_push(other, "origin", "main", result, &cancel), "push succeeds");

    check(git_fetch(repo, "origin", result, &cancel), "fetch succeeds");
    git_load_snapshot(repo, snapshot);
    check(snapshot.head.behind == 1, "fetch shows the branch behind");
    check(git_pull(repo, "origin", result, &cancel), "pull succeeds");
    git_load_snapshot(repo, snapshot);
    check(snapshot.head.behind == 0 && snapshot.commits.size() == 2, "pull brings the commit");

    // Several remotes, no origin, no upstream: nothing is guessed
    RepoSnapshot several;
    several.remotes = { "github", "backup" };
    check(!git_pick_remote(several, picked, upstream_branch),
        "several remotes without origin need a choice");
    several.head.upstream = "backup/feature/x";
    check(git_pick_remote(several, picked, upstream_branch) && picked == "backup" &&
        upstream_branch == "feature/x", "an upstream with slashes splits at its remote");

    cancel = 0;
    std::string cloned = root + "\\sync clone";
    check(git_clone(remote, cloned, result, &cancel), "clone succeeds");
    RepoSnapshot cloned_snapshot;
    check(git_load_snapshot(cloned, cloned_snapshot) && cloned_snapshot.commits.size() == 2 &&
        cloned_snapshot.head.upstream == "origin/main", "the clone has the commits and upstream");

    cancel = 1;
    check(!git_fetch(repo, "origin", result, &cancel) && result.is_cancelled,
        "a set cancel flag stops a fetch");
    std::string cancelled_clone = root + "\\cancelled clone";
    check(!git_clone(remote, cancelled_clone, result, &cancel) && !file_exists(cancelled_clone),
        "a cancelled clone leaves no folder behind");
}

// Commit only some changed lines of a file; the rest stays in the working tree.
static void test_partial_commit(const std::string& root)
{
    std::string repo = create_repo(root, "partial");
    write_file(repo + "\\p.txt", "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\n");
    run(repo, { "add", "p.txt" });
    run(repo, { "commit", "-q", "-m", "base" });

    // Change line b (first hunk) and replace k (second hunk); add "++x", which a parser
    // that looks for "+++" would take for a file header
    write_file(repo + "\\p.txt", "a\nB\nc\nd\ne\nf\ng\nh\ni\nj\nK\n++x\nl\n");
    std::vector<FileStatus> files;
    git_get_status(repo, files);
    const FileStatus* file = find_file(files, "p.txt");
    std::string diff;
    check(file != nullptr && git_get_diff(repo, *file, diff), "partial: diff loads");

    std::vector<DiffLine> lines;
    int max_columns = 0;
    git_parse_diff_lines(diff, lines, max_columns);
    std::vector<char> excluded(lines.size(), 0);
    bool is_plus_line_added = false;
    for (size_t i = 0; i < lines.size(); ++i)
    {
        std::string text = diff.substr(lines[i].start, lines[i].length);
        if (text == "+++x")
        {
            is_plus_line_added = lines[i].kind == DiffLineKind::ADDED;
        }
        // Leave out the second hunk's changes: "-k", "+K" and "+++x"
        if (text == "-k" || text == "+K" || text == "+++x")
        {
            excluded[i] = 1;
        }
    }
    check(is_plus_line_added, "an added line starting with ++ is an added line");

    std::string patch;
    check(git_build_partial_patch(diff, lines, excluded, patch), "partial: patch builds");
    GitResult result;
    check(git_commit_paths(repo, {}, { patch }, "only b", "", false, result),
        "partial: commit of the selected lines succeeds");
    GitResult shown;
    git_run(repo, { "show", "HEAD:p.txt" }, shown);
    check_equal(shown.output, "a\nB\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\n",
        "partial: the commit holds only the selected change");
    git_get_status(repo, files);
    check(find_file(files, "p.txt") != nullptr, "partial: the other changes stay uncommitted");

    std::vector<char> nothing(lines.size(), 1);
    check(!git_build_partial_patch(diff, lines, nothing, patch),
        "partial: nothing selected builds no patch");
}

// Known Git failures get a plain explanation; unknown ones don't.
static void test_explain_error()
{
    check(git_explain_error("fatal: Authentication failed for 'https://x/'") ==
        "Authentication failed while contacting the remote.", "authentication is explained");
    std::string rejected = git_explain_error(" ! [rejected]   main -> main (fetch first)");
    check(rejected.find("Pull first") != std::string::npos, "a rejected push says to pull first");
    check(git_explain_error("CONFLICT (content): Merge conflict in a.txt").find("conflicts") !=
        std::string::npos, "conflicts are explained");
    check(git_explain_error("fatal: something new").empty(), "unknown failures stay unexplained");
}

// Partial commits that used to go wrong: a kept old last line without a newline followed by
// a kept addition, and diff settings (noprefix) that changed the patch's paths.
static void test_partial_edge_cases(const std::string& root)
{
    std::string repo = create_repo(root, "partial edges");
    make_directory(repo + "\\src");
    write_file(repo + "\\src\\n.txt", "x\na");
    run(repo, { "add", "-A" });
    run(repo, { "commit", "-q", "-m", "base" });
    run(repo, { "config", "diff.noprefix", "true" });
    run(repo, { "config", "color.ui", "always" });

    write_file(repo + "\\src\\n.txt", "x\nb");
    std::vector<FileStatus> files;
    git_get_status(repo, files);
    const FileStatus* file = find_file(files, "src/n.txt");
    std::string diff;
    check(file != nullptr && git_get_diff(repo, *file, diff), "edges: diff loads");
    check(diff.find("a/src/n.txt") != std::string::npos && diff.find("\x1b[") == std::string::npos,
        "edges: diffs ignore diff.noprefix and colour settings");

    // Keep "a" (untick "-a"), keep "+b": the file must become "x\na\nb", not "x\nab"
    std::vector<DiffLine> lines;
    int max_columns = 0;
    git_parse_diff_lines(diff, lines, max_columns);
    std::vector<char> excluded(lines.size(), 0);
    for (size_t i = 0; i < lines.size(); ++i)
    {
        if (diff.compare(lines[i].start, lines[i].length, "-a") == 0)
        {
            excluded[i] = 1;
        }
    }
    std::string patch;
    GitResult result;
    check(git_build_partial_patch(diff, lines, excluded, patch) &&
        git_commit_paths(repo, {}, { patch }, "keep a", "", false, result),
        "edges: commit of a kept line without a newline succeeds");
    GitResult shown;
    git_run(repo, { "show", "HEAD:src/n.txt" }, shown);
    check_equal(shown.output, "x\na\nb", "edges: the kept line isn't glued to the added one");
}

// Remote names with '/', and detached HEAD, in the branch list.
static void test_branch_names(const std::string& root)
{
    std::string remote = root + "\\slash remote.git";
    make_directory(remote);
    run(remote, { "init", "-q", "--bare", "-b", "main" });
    std::string repo = create_repo(root, "branch names");
    commit_file(repo, "1\n", "one");
    run(repo, { "remote", "add", "team/x", remote });
    run(repo, { "push", "-q", "team/x", "main:feature/y" });
    run(repo, { "fetch", "-q", "team/x" });

    std::vector<BranchInfo> branches;
    check(git_get_branches(repo, branches), "branch names: list succeeds");
    const BranchInfo* remote_branch = nullptr;
    for (const BranchInfo& branch : branches)
    {
        if (branch.location == BranchLocation::REMOTE)
        {
            remote_branch = &branch;
        }
    }
    check(remote_branch != nullptr && remote_branch->name == "team/x/feature/y",
        "branch names: a remote with '/' keeps its whole branch name");
    GitResult result;
    check(remote_branch != nullptr && git_checkout_branch(repo, remote_branch->name, true, result),
        "branch names: switching to it succeeds");
    std::string current;
    check(git_get_current_branch(repo, current) && current == "feature/y",
        "branch names: the local branch is named without the remote");

    run(repo, { "switch", "-q", "--detach" });
    check(git_get_branches(repo, branches), "branch names: list in detached HEAD succeeds");
    bool has_detached_row = false;
    for (const BranchInfo& branch : branches)
    {
        has_detached_row = has_detached_row || branch.name.find('(') != std::string::npos;
    }
    check(!has_detached_row, "branch names: detached HEAD is not listed as a branch");
}

static void test_conflict(const std::string& root)
{
    std::string repo = create_repo(root, "conflict");
    commit_file(repo, "base\n", "base");
    run(repo, { "switch", "-q", "-c", "other" });
    commit_file(repo, "other\n", "other");
    run(repo, { "switch", "-q", "main" });
    commit_file(repo, "main\n", "main");

    GitResult result;
    check(!git_run(repo, { "merge", "other" }, result), "merge stops on the conflict");

    std::vector<FileStatus> files;
    check(git_get_status(repo, files), "status during a conflict succeeds");
    const FileStatus* conflicted = find_file(files, "a.txt");
    check(conflicted != nullptr && conflicted->is_conflicted, "conflicted file is marked");
    check(git_get_operation(repo) == RepoOperation::MERGE, "the merge in progress is found");

    // Resolve, mark resolved, continue: the merge commits
    write_file(repo + "\\a.txt", "resolved\n");
    check(git_mark_resolved(repo, { "a.txt" }, result), "mark resolved succeeds");
    check(git_continue_operation(repo, RepoOperation::MERGE, result), "continue merge commits");
    check(git_get_operation(repo) == RepoOperation::NONE, "no operation after continuing");

    // A second conflict, aborted: back to where it started
    run(repo, { "switch", "-q", "other" });
    commit_file(repo, "other again\n", "other again");
    run(repo, { "switch", "-q", "main" });
    commit_file(repo, "main again\n", "main again");
    git_run(repo, { "merge", "other" }, result);
    check(git_abort_operation(repo, RepoOperation::MERGE, result) &&
        git_get_operation(repo) == RepoOperation::NONE, "abort merge ends it");
    git_get_status(repo, files);
    check(files.empty(), "abort leaves a clean tree");
}

static void test_commit_paths(const std::string& root)
{
    std::string repo = create_repo(root, "commit paths");
    GitResult result;

    // First commit in a repository with no HEAD yet, with only one of two new files
    write_file(repo + "\\a.txt", "a\n");
    write_file(repo + "\\b.txt", "b\n");
    check(git_commit_paths(repo, { "a.txt" }, {}, "first", "", false, result),
        "first commit with no HEAD");
    std::vector<FileStatus> files;
    git_get_status(repo, files);
    check(files.size() == 1 && files[0].path == "b.txt" && files[0].index_status == '?',
        "unticked new file stays untracked");

    run(repo, { "add", "b.txt" });
    run(repo, { "commit", "-q", "-m", "add b" });
    write_file(repo + "\\c.txt", "c\n");
    run(repo, { "add", "c.txt" });
    run(repo, { "commit", "-q", "-m", "add c" });

    // Modify a, delete b, rename c to d; stage a from the "command line"
    write_file(repo + "\\a.txt", "a2\n");
    run(repo, { "add", "a.txt" });
    run(repo, { "rm", "-q", "b.txt" });
    run(repo, { "mv", "c.txt", "d.txt" });

    // Tick the deletion and the rename (both sides) but not a.txt
    check(git_commit_paths(repo, { "b.txt", "d.txt", "c.txt" }, {}, "delete and rename", "", false,
        result),
        "commit a deletion and a rename");
    git_get_status(repo, files);
    const FileStatus* modified = find_file(files, "a.txt");
    check(files.size() == 1 && modified != nullptr && modified->index_status == ' ' &&
        modified->worktree_status == 'M', "outside staging replaced: a.txt left unstaged");

    git_run(repo, { "show", "--name-status", "--format=", "HEAD" }, result);
    check(result.output.find("D\tb.txt") != std::string::npos &&
        result.output.find("R100\tc.txt\td.txt") != std::string::npos,
        "commit has the deletion and the rename");

    // Nothing ticked: the commit fails with git's reason on stdout
    check(!git_commit_paths(repo, {}, {}, "empty", "", false, result) &&
        git_error_text(result).find("no changes added") != std::string::npos,
        "empty selection fails with git's reason (from stdout)");
}

static void test_diff(const std::string& root)
{
    std::string repo = create_repo(root, "diff");
    write_file(repo + "\\a.txt", "one\ntwo\n");
    write_file(repo + "\\bin.dat", "x");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "init" });

    // One change staged, another only in the working tree
    write_file(repo + "\\a.txt", "ONE\ntwo\n");
    run(repo, { "add", "a.txt" });
    write_file(repo + "\\a.txt", "ONE\nTWO\n");

    FileStatus file;
    file.path = "a.txt";
    file.index_status = 'M';
    file.worktree_status = 'M';
    std::string diff;
    check(git_get_diff(repo, file, diff) && diff.find("+ONE") != std::string::npos &&
        diff.find("+TWO") != std::string::npos, "diff shows staged and unstaged changes together");

    FILE* binary = nullptr;
    _wfopen_s(&binary, to_wide(repo + "\\bin.dat").data(), L"wb");
    const char bytes[] = { 0, 1, 2, 0, 3 };
    fwrite(bytes, 1, sizeof(bytes), binary);
    fclose(binary);
    FileStatus binary_file;
    binary_file.path = "bin.dat";
    binary_file.worktree_status = 'M';
    check(git_get_diff(repo, binary_file, diff) && diff.find("Binary files") != std::string::npos,
        "binary change is reported as binary");

    std::vector<DiffLine> lines;
    int max_columns = 0;
    std::string sample = "diff --git a/x b/x\n--- a/x\n+++ b/x\n@@ -1 +1 @@\n-old\n+\tnew\n ctx";
    git_parse_diff_lines(sample, lines, max_columns);
    check(lines.size() == 7 && lines[0].kind == DiffLineKind::HEADER &&
        lines[1].kind == DiffLineKind::HEADER && lines[2].kind == DiffLineKind::HEADER &&
        lines[3].kind == DiffLineKind::HUNK && lines[4].kind == DiffLineKind::REMOVED &&
        lines[5].kind == DiffLineKind::ADDED && lines[6].kind == DiffLineKind::CONTEXT,
        "diff lines classified");
    check(max_columns == 18 && sample.substr(lines[5].start, lines[5].length) == "+\tnew",
        "diff line ranges and widest line (tab counts as 4)");
}

static void test_commit_details(const std::string& root)
{
    std::string repo = create_repo(root, "details");
    write_file(repo + "\\old.txt", "keep\n");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "init" });

    run(repo, { "mv", "old.txt", "new.txt" });
    write_file(repo + "\\added.txt", "hello\n");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "Subject line", "-m", "Body line one.\nBody line two." });

    std::vector<CommitInfo> commits;
    check(git_get_log(repo, commits) && !commits.empty() && commits[0].full_hash.size() == 40,
        "log includes full hashes");

    CommitDetails details;
    check(!commits.empty() && git_get_commit_details(repo, commits[0].full_hash, details),
        "commit details load");
    check_equal(details.message, "Subject line\n\nBody line one.\nBody line two.",
        "full message read");
    check(details.author == "Test" && details.email == "test@example.com" &&
        details.date.size() == 16, "author, email and absolute date read");

    const FileStatus* renamed = find_file(details.files, "new.txt");
    const FileStatus* added = find_file(details.files, "added.txt");
    check(details.files.size() == 2 && renamed != nullptr && renamed->index_status == 'R' &&
        renamed->old_path == "old.txt" && added != nullptr && added->index_status == 'A',
        "changed files include the rename and the addition");

    std::string diff;
    check(added != nullptr && git_get_commit_file_diff(repo, details.full_hash, *added, diff) &&
        diff.find("+hello") != std::string::npos, "file diff for a commit");
}

static bool file_exists(const std::string& path)
{
    return GetFileAttributesW(to_wide(path).data()) != INVALID_FILE_ATTRIBUTES;
}

static void test_discard(const std::string& root)
{
    std::string repo = create_repo(root, "discard");
    write_file(repo + "\\mod.txt", "original\n");
    write_file(repo + "\\gone.txt", "keep me\n");
    write_file(repo + "\\old.txt", "rename me\n");
    run(repo, { "add", "." });
    run(repo, { "commit", "-q", "-m", "init" });

    write_file(repo + "\\mod.txt", "changed\n");
    run(repo, { "add", "mod.txt" });
    write_file(repo + "\\mod.txt", "changed again\n");
    run(repo, { "rm", "-q", "gone.txt" });
    write_file(repo + "\\added.txt", "new\n");
    run(repo, { "add", "added.txt" });
    write_file(repo + "\\untracked.txt", "junk\n");
    run(repo, { "mv", "old.txt", "new.txt" });

    std::vector<FileStatus> files;
    git_get_status(repo, files);
    GitResult result;
    check(git_discard(repo, files, result), "discard every kind of change");

    git_get_status(repo, files);
    check(files.empty(), "working tree is clean after discarding everything");
    check(!file_exists(repo + "\\added.txt") && !file_exists(repo + "\\untracked.txt") &&
        !file_exists(repo + "\\new.txt"), "new, untracked and renamed-to files are gone");
    check(file_exists(repo + "\\gone.txt") && file_exists(repo + "\\old.txt"),
        "deleted and renamed-from files are back");

    // Repository with no commits: discarding a staged new file removes it
    std::string empty_repo = create_repo(root, "discard empty");
    write_file(empty_repo + "\\first.txt", "x\n");
    run(empty_repo, { "add", "first.txt" });
    git_get_status(empty_repo, files);
    check(git_discard(empty_repo, files, result) && !file_exists(empty_repo + "\\first.txt"),
        "discard in a repository with no commits");
}

static void test_amend(const std::string& root)
{
    std::string repo = create_repo(root, "amend");
    commit_file(repo, "1\n", "Frist");

    std::string message;
    bool is_pushed = true;
    check(git_get_last_commit(repo, message, is_pushed) && message == "Frist" && !is_pushed,
        "last commit message read, not pushed");

    // Reword and add a file in the same amend
    write_file(repo + "\\extra.txt", "extra\n");
    GitResult result;
    check(git_commit_paths(repo, { "extra.txt" }, {}, "First", "Now spelled right.", true, result),
        "amend with a file and a new message");
    std::vector<CommitInfo> commits;
    git_get_log(repo, commits);
    git_run(repo, { "show", "--name-only", "--format=", "HEAD" }, result);
    check(commits.size() == 1 && commits[0].subject == "First" &&
        result.output.find("extra.txt") != std::string::npos,
        "amend replaced the commit instead of adding one");

    check(git_commit_paths(repo, {}, {}, "First again", "", true, result),
        "amend with no files just rewords");

    std::string remote = root + "\\amend remote.git";
    make_directory(remote);
    run(remote, { "init", "-q", "--bare", "-b", "main" });
    run(repo, { "remote", "add", "origin", remote });
    run(repo, { "push", "-q", "-u", "origin", "main" });
    check(git_get_last_commit(repo, message, is_pushed) && is_pushed,
        "pushed commit is reported as pushed");
}

static void test_stash(const std::string& root)
{
    std::string repo = create_repo(root, "stash");
    commit_file(repo, "base\n", "base");

    write_file(repo + "\\a.txt", "changed\n");
    write_file(repo + "\\new.txt", "untracked\n");
    GitResult result;
    check(git_stash_push(repo, result), "stash push with tracked and untracked changes");

    std::vector<FileStatus> files;
    git_get_status(repo, files);
    check(files.empty(), "working tree clean after stashing");

    std::vector<StashInfo> stashes;
    check(git_get_stashes(repo, stashes) && stashes.size() == 1 &&
        stashes[0].ref == "stash@{0}" && stashes[0].branch == "main",
        "stash listed with its branch");

    std::string diff;
    check(git_get_stash_diff(repo, "stash@{0}", diff) &&
        diff.find("+changed") != std::string::npos, "stash diff shows the tracked change");
    printf("      (stash diff %s untracked files)\n",
        diff.find("new.txt") != std::string::npos ? "includes" : "omits, old git:");

    check(git_stash_pop(repo, "stash@{0}", result), "stash pop");
    git_get_status(repo, files);
    check(files.size() == 2 && git_get_stashes(repo, stashes) && stashes.empty(),
        "changes back and stash gone after pop");

    check(git_stash_push(repo, result) && git_stash_drop(repo, "stash@{0}", result) &&
        git_get_stashes(repo, stashes) && stashes.empty(), "stash drop");

    check(!git_stash_push(repo, result), "nothing to stash is reported as a failure");
}

static void test_persistence(const std::string& root)
{
    std::string directory = root + "\\app data \xC3\xBC\\"; // "ü"
    make_directory(directory.substr(0, directory.size() - 1));

    AppState saved;
    saved.active_repo = "C:\\repos\\caf\xC3\xA9 \"quoted\"";
    saved.recent_repos = { saved.active_repo, "D:\\other" };
    saved.left_column_width = 333.0f;
    saved.settings.git_path = "C:\\Program Files\\Git\\bin\\git.exe";
    saved.settings.is_auto_fetch_enabled = true;
    saved.settings.auto_fetch_interval_minutes = 7;
    saved.settings.theme = "washi";
    saved.settings.editor_path = "C:\\Program Files\\Editor\\ed.exe";
    saved.settings.is_discard_confirmed = false;
    check(persistence_save(saved, directory), "settings save to a non-ASCII folder");

    AppState loaded;
    persistence_load(loaded, directory);
    check_equal(loaded.restore_repo, saved.active_repo, "active repo round-trips");

    // A repository that couldn't be reopened yet (e.g. git missing) stays remembered
    AppState unopened;
    unopened.restore_repo = "C:\\repos\\later";
    check(persistence_save(unopened, directory), "save with only a restore repo");
    AppState reloaded;
    persistence_load(reloaded, directory);
    check_equal(reloaded.restore_repo, unopened.restore_repo, "unopened repo stays remembered");

    // A byte order mark (Notepad, PowerShell 5) must not swallow the first key
    write_file(directory + "repositories.toml",
        "\xEF\xBB\xBF" "active = \"C:\\\\bom\"\nrepos = []\n");
    AppState with_bom;
    persistence_load(with_bom, directory);
    check_equal(with_bom.restore_repo, "C:\\bom", "settings file with a BOM loads its first key");
    check(loaded.recent_repos == saved.recent_repos, "recent repos round-trip");
    check(loaded.left_column_width == 333.0f, "column width round-trips");
    check_equal(loaded.settings.git_path, saved.settings.git_path, "git path round-trips");
    check(loaded.settings.is_auto_fetch_enabled &&
        loaded.settings.auto_fetch_interval_minutes == 7, "auto-fetch settings round-trip");
    check(loaded.settings.theme == "washi", "theme round-trips");
    check(loaded.settings.editor_path == "C:\\Program Files\\Editor\\ed.exe" &&
        !loaded.settings.is_discard_confirmed && loaded.settings.is_stash_drop_confirmed,
        "editor and confirmation settings round-trip");

    // A hand-edited 0 would fetch on every frame: clamped on load
    write_file(directory + "settings.toml", "auto_fetch_interval_min = 0\n");
    AppState clamped;
    persistence_load(clamped, directory);
    check(clamped.settings.auto_fetch_interval_minutes == AUTO_FETCH_MIN_MINUTES,
        "an auto-fetch interval of 0 is clamped");

    // A file that doesn't parse is kept before the next save writes defaults over it
    write_file(directory + "settings.toml", "theme = = broken\n");
    AppState broken;
    persistence_load(broken, directory);
    check(file_exists(directory + "settings.toml.bad"),
        "an invalid settings file is kept as .bad");
    check(persistence_save(broken, directory) && !file_exists(directory + "settings.toml.tmp"),
        "saving replaces the file and leaves no temporary file");
}

// A commit for graph tests: its hash and its parents' (space separated).
static CommitInfo graph_commit(const char* hash, const char* parents)
{
    CommitInfo commit;
    commit.full_hash = hash;
    std::string list = parents;
    size_t start = 0;
    while (start < list.size())
    {
        size_t space = list.find(' ', start);
        size_t end = space == std::string::npos ? list.size() : space;
        commit.parents.push_back(list.substr(start, end - start));
        start = end + 1;
    }
    return commit;
}

// "dot lane | upper edges | lower edges", each edge "from>to".
static std::string describe_row(const GraphRow& row)
{
    std::string upper;
    std::string lower;
    for (const GraphEdge& edge : row.edges)
    {
        std::string& half = edge.is_lower ? lower : upper;
        half += (half.empty() ? "" : " ") + std::to_string(edge.from_lane) + ">" +
            std::to_string(edge.to_lane);
    }
    return std::to_string(row.lane) + " | " + upper + " | " + lower;
}

// The graph's lanes: straight history, a merge, a branch tip off the list, a truncated log.
static void test_graph()
{
    std::vector<GraphRow> rows;
    int lanes = 0;

    std::vector<CommitInfo> line = { graph_commit("c", "b"), graph_commit("b", "a"),
        graph_commit("a", "") };
    graph_build(line, rows, lanes);
    check(lanes == 1 && rows.size() == 3, "graph: straight history uses one lane");
    check_equal(describe_row(rows[0]), "0 |  | 0>0", "graph: the tip starts its line");
    check_equal(describe_row(rows[1]), "0 | 0>0 | 0>0", "graph: a middle commit passes through");
    check_equal(describe_row(rows[2]), "0 | 0>0 | ", "graph: the root ends its line");

    // m merges f (a side branch off a) into b
    std::vector<CommitInfo> merge = { graph_commit("m", "b f"), graph_commit("f", "a"),
        graph_commit("b", "a"), graph_commit("a", "") };
    graph_build(merge, rows, lanes);
    check(lanes == 2, "graph: a merge opens a second lane");
    check_equal(describe_row(rows[0]), "0 |  | 0>0 0>1", "graph: the merge forks to both parents");
    check_equal(describe_row(rows[1]), "1 | 0>0 1>1 | 1>1 0>0",
        "graph: the side branch keeps its lane");
    check_equal(describe_row(rows[2]), "0 | 0>0 1>1 | 0>0 1>1",
        "graph: both lines head for the fork point");
    check_equal(describe_row(rows[3]), "0 | 0>0 1>0 | ", "graph: lines join at the fork point");
    check(rows[0].color != rows[1].color, "graph: the side branch has its own colour");

    // A merge whose second parent is already on the list's main line: no new lane
    std::vector<CommitInfo> back = { graph_commit("m", "b a"), graph_commit("b", "a"),
        graph_commit("a", "") };
    graph_build(back, rows, lanes);
    check_equal(describe_row(rows[0]), "0 |  | 0>0 0>1", "graph: merge of an older commit");
    check_equal(describe_row(rows[2]), "0 | 0>0 1>0 | ", "graph: it joins at that commit");

    // The log stops before the parents: lines run off the bottom
    std::vector<CommitInfo> cut = { graph_commit("m", "x y") };
    graph_build(cut, rows, lanes);
    check_equal(describe_row(rows[0]), "0 |  | 0>0 0>1", "graph: missing parents run off");

    std::vector<CommitInfo> none;
    graph_build(none, rows, lanes);
    check(rows.empty() && lanes == 0, "graph: no commits, no lanes");
}

int main()
{
    SetConsoleOutputCP(CP_UTF8);

    std::string git;
    if (!git_find_executable(git))
    {
        printf("git not found on PATH\n");
        return 1;
    }

    std::string root = temp_root() + TEST_FOLDER_NAME;
    delete_tree(root);
    make_directory(root);

    test_repo_root(root);
    test_commit_message(root);
    test_status(root);
    test_branches_and_log(root);
    test_ahead_behind(root);
    test_sync(root);
    test_explain_error();
    test_graph();
    test_partial_commit(root);
    test_partial_edge_cases(root);
    test_branch_names(root);
    test_conflict(root);
    test_commit_paths(root);
    test_diff(root);
    test_commit_details(root);
    test_discard(root);
    test_amend(root);
    test_stash(root);
    test_persistence(root);

    delete_tree(root);
    printf("\n%d checks, %d failed\n", check_count, failure_count);
    return failure_count == 0 ? 0 : 1;
}
