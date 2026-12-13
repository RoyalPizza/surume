#include "jobs.hpp"

#include "git.hpp"
#include "log.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <string>
#include <vector>

// Single worker; the queue and results are shared with the UI thread under one lock
static HANDLE worker_thread = nullptr;
static HANDLE wake_event = nullptr;
static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE queue_changed = CONDITION_VARIABLE_INIT;
static std::vector<Job> queue;
static std::vector<JobResult> results;
static bool is_running_job = false;
static Job running_job;
static bool is_stop_requested = false;
static volatile long cancel_requested = 0; // read by git while a network job runs
constexpr double MILLISECONDS_PER_SECOND = 1000.0;

static bool is_mutation(JobKind kind)
{
    switch (kind)
    {
        case JobKind::COMMIT:
        case JobKind::CHECKOUT_BRANCH:
        case JobKind::CREATE_BRANCH:
        case JobKind::DELETE_BRANCH:
        case JobKind::DISCARD:
        case JobKind::STASH:
        case JobKind::STASH_AND_CHECKOUT:
        case JobKind::STASH_POP:
        case JobKind::STASH_DROP:
        case JobKind::FETCH:
        case JobKind::PULL:
        case JobKind::PUSH:
        case JobKind::PUBLISH:
        case JobKind::MARK_RESOLVED:
        case JobKind::CONTINUE_OPERATION:
        case JobKind::ABORT_OPERATION:
            return true;
        case JobKind::FIND_GIT:
        case JobKind::OPEN_REPO:
        case JobKind::REFRESH:
        case JobKind::LOAD_DIFF:
        case JobKind::LOAD_COMMIT:
        case JobKind::LOAD_COMMIT_DIFF:
        case JobKind::LOAD_LAST_COMMIT:
        case JobKind::LOAD_STASH_DIFF:
        case JobKind::CLONE: // creates a repository; the open one is untouched
        case JobKind::CHECK_RECENT:
            return false;
    }
    return false;
}

static bool is_network(JobKind kind)
{
    return kind == JobKind::FETCH || kind == JobKind::PULL || kind == JobKind::PUSH ||
        kind == JobKind::PUBLISH || kind == JobKind::CLONE;
}

static const char* job_label(JobKind kind)
{
    switch (kind)
    {
        case JobKind::FIND_GIT:
            return "Looking for Git";
        case JobKind::OPEN_REPO:
            return "Opening repository";
        case JobKind::REFRESH:
            return "Refreshing";
        case JobKind::LOAD_DIFF:
        case JobKind::LOAD_COMMIT_DIFF:
            return "Loading diff";
        case JobKind::LOAD_COMMIT:
        case JobKind::LOAD_LAST_COMMIT:
            return "Loading commit";
        case JobKind::COMMIT:
            return "Committing";
        case JobKind::CHECKOUT_BRANCH:
            return "Switching branch";
        case JobKind::CREATE_BRANCH:
            return "Creating branch";
        case JobKind::DELETE_BRANCH:
            return "Deleting branch";
        case JobKind::DISCARD:
            return "Discarding changes";
        case JobKind::STASH:
        case JobKind::STASH_AND_CHECKOUT:
            return "Stashing";
        case JobKind::STASH_POP:
            return "Restoring stash";
        case JobKind::STASH_DROP:
            return "Discarding stash";
        case JobKind::LOAD_STASH_DIFF:
            return "Loading stash";
        case JobKind::FETCH:
            return "Fetching";
        case JobKind::PULL:
            return "Pulling";
        case JobKind::PUSH:
            return "Pushing";
        case JobKind::PUBLISH:
            return "Publishing branch";
        case JobKind::MARK_RESOLVED:
            return "Marking resolved";
        case JobKind::CONTINUE_OPERATION:
            return "Continuing";
        case JobKind::ABORT_OPERATION:
            return "Aborting";
        case JobKind::CLONE:
            return "Cloning";
        case JobKind::CHECK_RECENT:
            return "Checking recent repositories";
    }
    return "Working";
}

// Run a mutation's command, then reload the snapshot whether or not it succeeded.
static void finish_mutation(const Job& job, bool is_success, const GitResult& git_result,
    JobResult& result)
{
    result.is_success = is_success;
    if (!is_success)
    {
        result.error = git_error_text(git_result);
    }
    result.has_snapshot = git_load_snapshot(job.repo_path, result.snapshot);
}

static std::vector<wchar_t> to_wide(const std::string& text)
{
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::vector<wchar_t> wide(length > 0 ? length : 1, L'\0');
    if (length > 0)
    {
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
    }
    return wide;
}

// A missing folder, or a folder that is no longer a Git repository, is a problem the picker
// shows. On the worker: a disconnected network drive can take seconds to answer.
static void check_recent_repos(const std::vector<std::string>& paths,
    std::vector<std::string>& problems)
{
    problems.assign(paths.size(), "");
    for (size_t i = 0; i < paths.size(); ++i)
    {
        DWORD folder = GetFileAttributesW(to_wide(paths[i]).data());
        if (folder == INVALID_FILE_ATTRIBUTES || (folder & FILE_ATTRIBUTE_DIRECTORY) == 0)
        {
            problems[i] = "The folder no longer exists.";
        }
        else if (GetFileAttributesW(to_wide(paths[i] + "\\.git").data()) ==
            INVALID_FILE_ATTRIBUTES)
        {
            problems[i] = "The folder is no longer a Git repository.";
        }
    }
}

// finish_mutation for network jobs: a cancel isn't an error to show.
static void finish_network(const Job& job, bool is_success, const GitResult& git_result,
    JobResult& result)
{
    finish_mutation(job, is_success, git_result, result);
    result.is_cancelled = git_result.is_cancelled;
    if (result.is_cancelled)
    {
        result.error.clear();
    }
}

static void run_open_repo(const Job& job, JobResult& result)
{
    std::string root;
    if (!git_get_repo_root(job.text, root))
    {
        result.error = job.text2;
        return;
    }

    result.repo_path = root;
    result.has_snapshot = git_load_snapshot(root, result.snapshot);
    result.is_success = result.has_snapshot;
    if (!result.is_success)
    {
        result.error = "Could not read the repository status: " + root;
    }
}

static void run_job(const Job& job, JobResult& result)
{
    result.kind = job.kind;
    result.generation = job.generation;
    result.repo_path = job.repo_path;

    GitResult git_result;
    switch (job.kind)
    {
        case JobKind::FIND_GIT:
            git_set_executable(job.text);
            result.is_success = git_find_executable(result.git_executable);
            if (!result.is_success)
            {
                result.error = job.text.empty() ?
                    "Git is not installed or could not be found on PATH." :
                    "Git could not be run from " + job.text + ".";
            }
            break;

        case JobKind::OPEN_REPO:
            run_open_repo(job, result);
            break;

        case JobKind::REFRESH:
            result.has_snapshot = git_load_snapshot(job.repo_path, result.snapshot);
            result.is_success = result.has_snapshot;
            if (!result.is_success)
            {
                result.error = "Could not read the repository status.";
            }
            break;

        case JobKind::LOAD_DIFF:
            result.diff_path = job.file.path;
            result.is_success = git_get_diff(job.repo_path, job.file, result.diff);
            break;

        case JobKind::LOAD_COMMIT:
            result.commit_hash = job.text;
            result.is_success = git_get_commit_details(job.repo_path, job.text,
                result.commit_details);
            break;

        case JobKind::LOAD_COMMIT_DIFF:
            result.commit_hash = job.text;
            result.diff_path = job.file.path;
            result.is_success = git_get_commit_file_diff(job.repo_path, job.text, job.file,
                result.diff);
            break;

        case JobKind::LOAD_LAST_COMMIT:
            result.is_success = git_get_last_commit(job.repo_path, result.message,
                result.is_pushed);
            break;

        case JobKind::COMMIT:
        {
            bool is_success = git_commit_paths(job.repo_path, job.paths, job.patches, job.text,
                job.text2, job.flag, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::CHECKOUT_BRANCH:
        {
            bool is_success = git_checkout_branch(job.repo_path, job.text, job.flag, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::CREATE_BRANCH:
        {
            bool is_success = git_create_branch(job.repo_path, job.text, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::DELETE_BRANCH:
        {
            bool is_success = git_delete_branch(job.repo_path, job.text, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::DISCARD:
        {
            bool is_success = git_discard(job.repo_path, job.files, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::STASH:
        {
            bool is_success = git_stash_push(job.repo_path, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::STASH_AND_CHECKOUT:
        {
            bool is_success = git_stash_push(job.repo_path, git_result);
            if (is_success && !git_checkout_branch(job.repo_path, job.text, job.flag, git_result))
            {
                // Don't leave the changes hidden in a stash: put them back, keep the error
                GitResult restore;
                if (!git_stash_pop(job.repo_path, "stash@{0}", restore))
                {
                    LOG_ERROR("stash and switch: switch failed and the stash couldn't be "
                        "restored: %s", git_error_text(restore).c_str());
                }
                is_success = false;
            }
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::STASH_POP:
        {
            bool is_success = git_stash_pop(job.repo_path, job.text, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::STASH_DROP:
        {
            bool is_success = git_stash_drop(job.repo_path, job.text, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::LOAD_STASH_DIFF:
            result.diff_path = job.text;
            result.is_success = git_get_stash_diff(job.repo_path, job.text, result.diff);
            break;

        case JobKind::FETCH:
        {
            result.is_automatic = job.flag;
            bool is_success = git_fetch(job.repo_path, job.text, git_result, &cancel_requested);
            finish_network(job, is_success, git_result, result);
            break;
        }

        case JobKind::PULL:
        {
            bool is_success = git_pull(job.repo_path, job.text, git_result,
                &cancel_requested);
            finish_network(job, is_success, git_result, result);
            break;
        }

        case JobKind::PUSH:
        {
            bool is_success = git_push(job.repo_path, job.text, job.text2, git_result,
                &cancel_requested);
            finish_network(job, is_success, git_result, result);
            break;
        }

        case JobKind::PUBLISH:
        {
            bool is_success = git_publish(job.repo_path, job.text, job.text2, git_result,
                &cancel_requested);
            finish_network(job, is_success, git_result, result);
            break;
        }

        case JobKind::MARK_RESOLVED:
        {
            bool is_success = git_mark_resolved(job.repo_path, job.paths, git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        // The operation is looked up now: the snapshot the GUI saw may be stale
        case JobKind::CONTINUE_OPERATION:
        {
            bool is_success = git_continue_operation(job.repo_path,
                git_get_operation(job.repo_path), git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::ABORT_OPERATION:
        {
            bool is_success = git_abort_operation(job.repo_path,
                git_get_operation(job.repo_path), git_result);
            finish_mutation(job, is_success, git_result, result);
            break;
        }

        case JobKind::CHECK_RECENT:
            result.paths = job.paths;
            check_recent_repos(job.paths, result.problems);
            result.is_success = true;
            break;

        case JobKind::CLONE:
            result.message = job.text2;
            result.is_success = git_clone(job.text, job.text2, git_result, &cancel_requested);
            result.is_cancelled = git_result.is_cancelled;
            if (!result.is_success && !result.is_cancelled)
            {
                result.error = git_error_text(git_result);
            }
            break;
    }
}

static DWORD WINAPI worker_main(LPVOID)
{
    while (true)
    {
        Job job;
        AcquireSRWLockExclusive(&lock);
        while (queue.empty() && !is_stop_requested)
        {
            SleepConditionVariableSRW(&queue_changed, &lock, INFINITE, 0);
        }
        if (is_stop_requested)
        {
            ReleaseSRWLockExclusive(&lock);
            return 0;
        }
        job = queue.front();
        queue.erase(queue.begin());
        running_job = job;
        is_running_job = true;
        // A stop sets the flag after is_stop_requested, under the lock: never clear it then
        if (!is_stop_requested)
        {
            InterlockedExchange(&cancel_requested, 0);
        }
        ReleaseSRWLockExclusive(&lock);

        LOG_INFO("job start: %s", job_label(job.kind));
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        JobResult result;
        run_job(job, result);
        QueryPerformanceCounter(&end);
        result.duration_ms = (double)(end.QuadPart - start.QuadPart) * MILLISECONDS_PER_SECOND /
            (double)frequency.QuadPart;
        result.label = job_label(job.kind);
        LOG_INFO("job done: %s ok=%d in %.1f ms", result.label, (int)result.is_success,
            result.duration_ms);

        AcquireSRWLockExclusive(&lock);
        results.push_back(result);
        is_running_job = false;
        ReleaseSRWLockExclusive(&lock);
        SetEvent(wake_event);
    }
}

bool jobs_start()
{
    wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (wake_event == nullptr)
    {
        LOG_ERROR("jobs_start: CreateEvent failed: %u", (unsigned)GetLastError());
        return false;
    }

    worker_thread = CreateThread(nullptr, 0, worker_main, nullptr, 0, nullptr);
    if (worker_thread == nullptr)
    {
        LOG_ERROR("jobs_start: CreateThread failed: %u", (unsigned)GetLastError());
        CloseHandle(wake_event);
        wake_event = nullptr;
        return false;
    }
    return true;
}

void jobs_stop()
{
    if (worker_thread == nullptr)
    {
        return;
    }

    // Stop first, then cancel: the worker only clears the cancel flag when no stop is
    // requested, so a network job (no timeout) can't start after this and hang the exit
    AcquireSRWLockExclusive(&lock);
    is_stop_requested = true;
    queue.clear();
    InterlockedExchange(&cancel_requested, 1);
    ReleaseSRWLockExclusive(&lock);
    WakeConditionVariable(&queue_changed);

    WaitForSingleObject(worker_thread, INFINITE);
    CloseHandle(worker_thread);
    CloseHandle(wake_event);
    worker_thread = nullptr;
    wake_event = nullptr;
}

void jobs_push(const Job& job)
{
    AcquireSRWLockExclusive(&lock);
    bool is_duplicate = false;
    if (job.kind == JobKind::REFRESH)
    {
        for (const Job& queued : queue)
        {
            if (queued.kind == JobKind::REFRESH && queued.repo_path == job.repo_path)
            {
                is_duplicate = true;
            }
        }
    }
    if (!is_duplicate)
    {
        queue.push_back(job);
    }
    ReleaseSRWLockExclusive(&lock);
    WakeConditionVariable(&queue_changed);
}

bool jobs_pop_result(JobResult& result)
{
    AcquireSRWLockExclusive(&lock);
    bool has_result = !results.empty();
    if (has_result)
    {
        result = results.front();
        results.erase(results.begin());
    }
    ReleaseSRWLockExclusive(&lock);
    return has_result;
}

void jobs_cancel_network()
{
    InterlockedExchange(&cancel_requested, 1);
}

void* jobs_wake_event()
{
    return wake_event;
}

bool jobs_get_status(bool& is_mutation_pending, bool& is_network_running,
    std::string& running_label)
{
    AcquireSRWLockShared(&lock);
    is_network_running = is_running_job && is_network(running_job.kind);
    bool is_busy = is_running_job || !queue.empty();
    is_mutation_pending = is_running_job && is_mutation(running_job.kind);
    for (const Job& queued : queue)
    {
        is_mutation_pending = is_mutation_pending || is_mutation(queued.kind);
    }
    running_label = is_running_job ? job_label(running_job.kind) : "";
    ReleaseSRWLockShared(&lock);
    return is_busy;
}
