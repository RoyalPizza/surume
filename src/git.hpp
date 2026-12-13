#pragma once

#include "model.hpp"

#include <string>
#include <vector>

struct GitResult
{
    int exit_code = -1;
    std::string output;       // stdout
    std::string error_output; // stderr
    bool is_cancelled = false; // a network command stopped by its cancel flag
};

// Use this git executable for every command (empty: "git" from PATH). Call before any command
// runs on another thread; the worker thread sets it through a FIND_GIT job.
void git_set_executable(const std::string& path);

// Run git with args in repo_path (empty = current directory). Arguments are passed as a
// vector and quoted for the Windows command line; there is no shell. Text is UTF-8. Local
// commands are stopped after a fixed timeout. Returns true if git ran and exited 0. result is
// filled either way.
bool git_run(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result);

// git_run for commands that talk to a remote: no timeout, and stopped (with every helper it
// started, like credential managers) as soon as *cancel becomes non-zero. Returns false if
// cancelled, with result.is_cancelled set.
bool git_run_network(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result, const volatile long* cancel);

// Check that the configured git runs. Returns false if it can't; executable is set to its
// version line.
bool git_find_executable(std::string& executable);

// List the repository's remotes. Returns false on error.
bool git_get_remotes(const std::string& repo_path, std::vector<std::string>& remotes);

// Fetch from a remote. Returns false on failure or cancel.
bool git_fetch(const std::string& repo_path, const std::string& remote, GitResult& result,
    const volatile long* cancel);

// Pull the current branch from its upstream: fetch remote (the only part cancel can stop),
// then merge, or rebase when pull.rebase says so, honouring pull.ff. Returns false on failure
// (including conflicts) or cancel.
bool git_pull(const std::string& repo_path, const std::string& remote, GitResult& result,
    const volatile long* cancel);

// Push the current branch to its upstream branch, upstream_branch without the remote
// ("feature/x" for "origin/feature/x"). Returns false on failure or cancel.
bool git_push(const std::string& repo_path, const std::string& remote,
    const std::string& upstream_branch, GitResult& result, const volatile long* cancel);

// The remote that sync talks to: the upstream's remote, else origin, else the only remote.
// upstream_branch is the upstream without the remote ("feature/x"), empty with no upstream.
// Returns false when there is none to pick: no remotes, the upstream's remote is gone, or
// several remotes without origin for a branch that has no upstream.
bool git_pick_remote(const RepoSnapshot& snapshot, std::string& remote,
    std::string& upstream_branch);

// Clone url into folder (which must not exist or be empty). Returns false on failure or
// cancel; a cancelled clone may leave a partly filled folder.
bool git_clone(const std::string& url, const std::string& folder, GitResult& result,
    const volatile long* cancel);

// Push the current branch to remote under the same name and make it the upstream. Returns
// false on failure or cancel.
bool git_publish(const std::string& repo_path, const std::string& remote,
    const std::string& branch, GitResult& result, const volatile long* cancel);

// Validate path as a repository root. Returns false if path isn't inside a work tree or is
// a subfolder of one. root is the normalized root with backslashes.
bool git_get_repo_root(const std::string& path, std::string& root);

// Read the current branch name. Returns false on detached HEAD or error.
bool git_get_current_branch(const std::string& repo_path, std::string& branch);

// List local branches plus remote branches that have no local counterpart.
// Returns false if the local branch query fails.
bool git_get_branches(const std::string& repo_path, std::vector<BranchInfo>& branches);

// Check out an existing branch. For a remote branch ("origin/x"), creates a local tracking
// branch. Returns false on failure; result holds git's error output.
bool git_checkout_branch(const std::string& repo_path, const std::string& name,
    bool is_remote, GitResult& result);

// Create a branch from HEAD and check it out. Returns false on failure.
bool git_create_branch(const std::string& repo_path, const std::string& name,
    GitResult& result);

// Safe-delete a local branch (fails if unmerged). Returns false on failure.
bool git_delete_branch(const std::string& repo_path, const std::string& name,
    GitResult& result);

// Commit staged changes. description may be empty. Returns false on failure.
bool git_commit(const std::string& repo_path, const std::string& summary,
    const std::string& description, GitResult& result);

// Make the index hold exactly the working-tree state of paths (everything else as in HEAD),
// then commit. Staging done outside Surume is replaced. Paths are literal, not globs; include
// both sides of a rename. Returns false on failure; result holds the failing command's output.
// With is_amend, the last commit is replaced instead (paths may then be empty to reword it).
// patches (from git_build_partial_patch) add parts of other files on top of paths.
bool git_commit_paths(const std::string& repo_path, const std::vector<std::string>& paths,
    const std::vector<std::string>& patches, const std::string& summary,
    const std::string& description, bool is_amend, GitResult& result);

// Read the last commit's full message, and whether that commit is already on a remote-tracking
// branch (amending it would rewrite published history). Returns false if there is no commit.
bool git_get_last_commit(const std::string& repo_path, std::string& message, bool& is_pushed);

// Throw away the changes to files: tracked files go back to HEAD (index and working tree,
// both sides of a rename), untracked files are deleted. Returns false on failure.
bool git_discard(const std::string& repo_path, const std::vector<FileStatus>& files,
    GitResult& result);

// Stash every change, including untracked files. Returns false on failure (including when
// there is nothing to stash).
bool git_stash_push(const std::string& repo_path, GitResult& result);

// List stashes, newest first, with the branch each was made on. Returns false on error.
bool git_get_stashes(const std::string& repo_path, std::vector<StashInfo>& stashes);

// Build the diff a stash would apply, including its untracked files where git supports it.
// Returns false if git produced none.
bool git_get_stash_diff(const std::string& repo_path, const std::string& ref, std::string& diff);

// Apply a stash and drop it. Returns false on failure; on conflicts the stash is kept.
bool git_stash_pop(const std::string& repo_path, const std::string& ref, GitResult& result);

// Delete a stash without applying it. Returns false on failure.
bool git_stash_drop(const std::string& repo_path, const std::string& ref, GitResult& result);

// Read recent commits on the current branch, newest first and children before parents
// (topological order). Returns false on error (including a repository with no commits yet).
bool git_get_log(const std::string& repo_path, std::vector<CommitInfo>& commits);

// Read a commit's metadata, full message and changed files (merges compare with their first
// parent). Returns false if the commit can't be read.
bool git_get_commit_details(const std::string& repo_path, const std::string& hash,
    CommitDetails& details);

// Build the diff of one file in a commit (both paths for a rename). Returns false if git
// produced none.
bool git_get_commit_file_diff(const std::string& repo_path, const std::string& hash,
    const FileStatus& file, std::string& diff);

// Read the current branch, its upstream and ahead/behind counts, and the index and working
// tree status of every changed file, in one git call. Returns false on error.
bool git_get_status(const std::string& repo_path, BranchStatus& branch,
    std::vector<FileStatus>& files);

// git_get_status without the branch information.
bool git_get_status(const std::string& repo_path, std::vector<FileStatus>& files);

// Build a unified diff of one file's working tree against HEAD (staged and unstaged changes
// together). Untracked files diff against an empty file. Returns false if git produced none.
bool git_get_diff(const std::string& repo_path, const FileStatus& file, std::string& diff);

// Split a unified diff into classified lines (ranges into diff) and report the widest line
// in columns, counting a tab as 4.
void git_parse_diff_lines(const std::string& diff, std::vector<DiffLine>& lines,
    int& max_columns);

// Build a patch for git apply --cached from one file's diff (as split by git_parse_diff_lines),
// keeping only the selected changes: excluded added lines are dropped, excluded removed lines
// become context, and hunks with no selected change are left out. is_excluded has an entry
// per line; only added and removed lines are read. Hunk counts are left for git apply
// --recount. Returns false when no change is selected.
bool git_build_partial_patch(const std::string& diff, const std::vector<DiffLine>& lines,
    const std::vector<char>& is_excluded, std::string& patch);

// Find a merge, rebase, cherry-pick or revert that is in progress. Returns NONE when there is
// none or the repository's Git directory can't be found.
RepoOperation git_get_operation(const std::string& repo_path);

// Stage conflicted files as resolved (git add). Returns false on failure.
bool git_mark_resolved(const std::string& repo_path, const std::vector<std::string>& paths,
    GitResult& result);

// Continue the operation in progress with its prepared message (no editor). Returns false
// on failure, e.g. while conflicts remain.
bool git_continue_operation(const std::string& repo_path, RepoOperation operation,
    GitResult& result);

// Abort the operation in progress, back to where it started. Returns false on failure.
bool git_abort_operation(const std::string& repo_path, RepoOperation operation,
    GitResult& result);

// Read branch, branches, status and log into snapshot. Returns false if the status query
// fails (the repository is unusable); lists are left empty for any other query that fails.
bool git_load_snapshot(const std::string& repo_path, RepoSnapshot& snapshot);

// A plain-language explanation of a known Git failure (authentication, conflicts, a rejected
// push, ...) from its error text, or empty when it isn't one Surume recognizes.
std::string git_explain_error(const std::string& error_text);

// The message to show for a failed command: stderr, or stdout when stderr is empty (some
// failures, like "nothing to commit", are reported on stdout). Trimmed.
std::string git_error_text(const GitResult& result);
