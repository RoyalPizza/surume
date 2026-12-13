#pragma once

#include "model.hpp"

#include <string>
#include <vector>

// Git work that runs on the worker thread. Mutating kinds end with a fresh snapshot.
enum class JobKind
{
    FIND_GIT,        // text: git executable (empty: PATH); set it and check that it runs
    OPEN_REPO,       // text: path to validate and load; text2: message if it isn't a repo
    REFRESH,
    LOAD_DIFF,       // file: the file to diff
    LOAD_COMMIT,     // text: commit hash
    LOAD_COMMIT_DIFF, // text: commit hash, file: the file in that commit
    COMMIT,          // paths: files, patches: parts of files, text: summary, text2:
                     // description, flag: amend
    LOAD_LAST_COMMIT, // read the last commit's message and whether it's pushed
    CHECKOUT_BRANCH, // text: branch name, flag: is a remote branch
    CREATE_BRANCH,   // text: branch name
    DELETE_BRANCH,   // text: branch name
    DISCARD,         // files: the changes to throw away
    STASH,
    STASH_AND_CHECKOUT, // text: branch name, flag: is a remote branch
    STASH_POP,       // text: stash ref
    STASH_DROP,      // text: stash ref
    LOAD_STASH_DIFF, // text: stash ref
    FETCH,           // text: remote; flag: automatic (failures aren't shown)
    PULL,            // text: remote, for the label
    PUSH,            // text: remote, text2: upstream branch without the remote
    PUBLISH,         // text: remote, text2: branch
    MARK_RESOLVED,   // paths: conflicted files
    CONTINUE_OPERATION, // continue the merge, rebase, cherry-pick or revert in progress
    ABORT_OPERATION, // abort it
    CLONE,           // text: URL, text2: folder to create; no repository
    CHECK_RECENT,    // paths: recent repositories to look at on disk; no repository
};

struct Job
{
    JobKind kind = JobKind::REFRESH;
    int generation = 0;    // AppState::repo_generation when queued
    std::string repo_path; // empty for FIND_GIT
    std::string text;
    std::string text2;
    bool flag = false;
    FileStatus file;
    std::vector<std::string> paths;
    std::vector<std::string> patches;
    std::vector<FileStatus> files;
};

struct JobResult
{
    JobKind kind = JobKind::REFRESH;
    int generation = 0;
    std::string repo_path; // for OPEN_REPO: the validated root
    bool is_success = false;
    std::string error;     // user-facing; empty on success
    bool has_snapshot = false;
    RepoSnapshot snapshot;
    std::string diff;
    std::string diff_path; // file the diff belongs to
    std::string commit_hash; // for LOAD_COMMIT and LOAD_COMMIT_DIFF
    CommitDetails commit_details;
    std::string message;     // for LOAD_LAST_COMMIT; the new folder for CLONE
    bool is_pushed = false;  // for LOAD_LAST_COMMIT
    std::string git_executable; // for FIND_GIT
    bool is_cancelled = false;  // a network job stopped by jobs_cancel_network
    bool is_automatic = false;  // an automatic fetch
    std::vector<std::string> paths;    // for CHECK_RECENT: the repositories checked
    std::vector<std::string> problems; // for CHECK_RECENT: per path, empty or what's wrong
    double duration_ms = 0.0;   // how long the worker spent on it
    const char* label = "";    // what it was, for logs and profiles
};

// Start the worker thread. Returns false if the thread or its event couldn't be created.
bool jobs_start();

// Ask the worker to finish its current job and exit, and wait for it. Queued jobs are dropped.
void jobs_stop();

// Queue a job. A REFRESH for a repository that already has one waiting is dropped.
void jobs_push(const Job& job);

// Take the oldest finished result. Returns false when there is none.
bool jobs_pop_result(JobResult& result);

// Event the worker signals when a result is ready, for MsgWaitForMultipleObjects. A Win32
// HANDLE, typed void* to keep <windows.h> out of this header.
void* jobs_wake_event();

// Stop the running network job (fetch, pull, push, publish), if any. Its result reports the
// cancel; other jobs ignore it.
void jobs_cancel_network();

// Report whether jobs are queued or running, whether any of them changes the repository,
// whether the running one is a network job, and a label for it. Returns false when idle.
bool jobs_get_status(bool& is_mutation_pending, bool& is_network_running,
    std::string& running_label);
