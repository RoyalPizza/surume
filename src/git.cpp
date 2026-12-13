#include "git.hpp"

#include "graph.hpp"
#include "log.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

constexpr DWORD QUERY_TIMEOUT_MILLISECONDS = 60000; // read-only commands only
constexpr DWORD PIPE_BUFFER_SIZE = 1024 * 1024;     // git rarely has to wait for us
constexpr const char* DEFAULT_GIT_PROGRAM = "git";
constexpr int EXIT_TEXT_SIZE = 64;
constexpr DWORD POLL_INTERVAL_MILLISECONDS = 10;
constexpr DWORD PIPE_READ_SIZE = 64 * 1024;
constexpr int MAX_LOG_COMMITS = 100;
constexpr char LOG_FIELD_SEPARATOR = '\x1f';
constexpr size_t LOG_FIELD_COUNT = 6; // short hash, hash, parents, author, date, subject
constexpr size_t DETAILS_FIELD_COUNT = 5; // hash, author, email, date, message
constexpr size_t STATUS_V2_MIN_ENTRY = 3; // "? x"
// Space-separated fields before the path in porcelain v2 entries
constexpr int ORDINARY_FIELDS = 8;  // "1 XY sub mH mI mW hH hI path"
constexpr int RENAME_FIELDS = 9;    // "2 XY sub mH mI mW hH hI Xscore path"
constexpr int UNMERGED_FIELDS = 10; // "u XY sub m1 m2 m3 mW h1 h2 h3 path"
constexpr DWORD RESOLVED_PATH_SIZE = 32768; // longest Windows path
constexpr int DIFF_TAB_COLUMNS = 4;
constexpr const char* DIFF_FILE_PREFIX = "diff ";
constexpr int DIFF_FILE_PREFIX_LENGTH = 5;
// Diff options that make the output plain unified diff whatever the user's configuration: no
// external diff tool, colours or textconv filters, and the a/ b/ prefixes git apply expects
// (diff.noprefix and diff.mnemonicPrefix would change them).
constexpr const char* PLAIN_DIFF_OPTIONS[] = { "--no-ext-diff", "--no-color", "--no-textconv",
    "--src-prefix=a/", "--dst-prefix=b/" };
constexpr const char* EMPTY_TREE_HASH = "4b825dc642cb6eb9a060e54bf8d69288fbee4904";

// The git executable; set on the thread that runs commands (see git_set_executable)
static std::string git_program = DEFAULT_GIT_PROGRAM;

// Environment for git: Surume's own, plus variables that keep git from waiting on a prompt or
// an editor nobody can see. Built on first use by the thread that runs commands. Only git
// gets these; terminals and editors Surume opens keep the user's environment.
static std::vector<wchar_t> git_environment;
constexpr const wchar_t* GIT_ENVIRONMENT_OVERRIDES[] = {
    L"GIT_TERMINAL_PROMPT=0", // ask credential helpers, never the console
    L"GIT_EDITOR=true",       // continue a rebase or merge with its prepared message
};

// Convert UTF-8 to a null-terminated UTF-16 buffer for Win32 W functions.
static std::vector<wchar_t> to_wide(const std::string& text)
{
    int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (len <= 0)
    {
        return std::vector<wchar_t>(1, L'\0');
    }

    std::vector<wchar_t> wide(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), len);
    return wide;
}

// Append one argument using the Windows command-line quoting rules, so git's argument
// parser gives back exactly the original text. Backslashes are only special before a quote.
static void append_quoted_argument(std::string& command_line, const std::string& argument)
{
    if (!argument.empty() && argument.find_first_of(" \t\n\v\"") == std::string::npos)
    {
        command_line += argument;
        return;
    }

    command_line += '"';
    size_t backslash_count = 0;
    for (char c : argument)
    {
        if (c == '\\')
        {
            ++backslash_count;
            continue;
        }

        if (c == '"')
        {
            command_line.append(backslash_count * 2 + 1, '\\');
        }
        else
        {
            command_line.append(backslash_count, '\\');
        }
        command_line += c;
        backslash_count = 0;
    }
    command_line.append(backslash_count * 2, '\\');
    command_line += '"';
}

// Read whatever is waiting in the pipe. Returns the number of bytes read.
static size_t drain_pipe(HANDLE pipe, std::string& destination)
{
    char chunk[PIPE_READ_SIZE];
    DWORD available = 0;
    size_t total = 0;
    while (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0)
    {
        DWORD to_read = available < PIPE_READ_SIZE ? available : PIPE_READ_SIZE;
        DWORD read_count = 0;
        if (!ReadFile(pipe, chunk, to_read, &read_count, nullptr) || read_count == 0)
        {
            break;
        }
        destination.append(chunk, read_count);
        total += read_count;
    }
    return total;
}

static std::string trim_end(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
    {
        text.pop_back();
    }
    return text;
}

static std::string to_utf8(const wchar_t* text)
{
    int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1)
    {
        return "";
    }

    std::string utf8(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), len, nullptr, nullptr);
    utf8.pop_back(); // terminator
    return utf8;
}

// Resolve 8.3 short names, subst drives and symlinks to the real long path, so two spellings
// of one folder compare equal. Returns path unchanged if it can't be opened.
static std::string resolve_path(const std::string& path)
{
    std::vector<wchar_t> wide_path = to_wide(path);
    HANDLE handle = CreateFileW(wide_path.data(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return path;
    }

    std::vector<wchar_t> final_path(RESOLVED_PATH_SIZE, L'\0');
    DWORD len = GetFinalPathNameByHandleW(handle, final_path.data(), RESOLVED_PATH_SIZE,
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(handle);
    if (len == 0 || len >= RESOLVED_PATH_SIZE)
    {
        return path;
    }

    // Strip the \\?\ prefix GetFinalPathNameByHandle adds
    const wchar_t* start = final_path.data();
    if (wcsncmp(start, L"\\\\?\\UNC\\", 8) == 0)
    {
        return "\\\\" + to_utf8(start + 8);
    }
    if (wcsncmp(start, L"\\\\?\\", 4) == 0)
    {
        start += 4;
    }
    return to_utf8(start);
}

static bool starts_with(const std::string& text, const char* prefix)
{
    return text.compare(0, strlen(prefix), prefix) == 0;
}

static std::string to_backslashes(std::string path)
{
    for (char& c : path)
    {
        if (c == '/')
        {
            c = '\\';
        }
    }
    return path;
}

// Split text on separator, keeping empty pieces and stripping a trailing '\r' from each.
static std::vector<std::string> split(const std::string& text, char separator)
{
    std::vector<std::string> pieces;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find(separator, start);
        if (end == std::string::npos)
        {
            end = text.size();
        }

        std::string piece = text.substr(start, end - start);
        if (!piece.empty() && piece.back() == '\r')
        {
            piece.pop_back();
        }
        pieces.push_back(piece);
        start = end + 1;
    }
    return pieces;
}

// -------------------------------------------------------------------------

static void add_plain_diff_options(std::vector<std::string>& args)
{
    for (const char* option : PLAIN_DIFF_OPTIONS)
    {
        args.push_back(option);
    }
}

void git_set_executable(const std::string& path)
{
    git_program = path.empty() ? DEFAULT_GIT_PROGRAM : path;
    LOG_INFO("git_set_executable: '%s'", git_program.c_str());
}

// Copy this process's environment, minus the variables Surume overrides, plus the overrides.
static void build_git_environment()
{
    git_environment.clear();
    wchar_t* block = GetEnvironmentStringsW();
    if (block != nullptr)
    {
        for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1)
        {
            bool is_overridden = false;
            for (const wchar_t* override_entry : GIT_ENVIRONMENT_OVERRIDES)
            {
                size_t name_length = wcschr(override_entry, L'=') - override_entry + 1;
                is_overridden = is_overridden ||
                    _wcsnicmp(entry, override_entry, name_length) == 0;
            }
            if (!is_overridden)
            {
                git_environment.insert(git_environment.end(), entry, entry + wcslen(entry) + 1);
            }
        }
        FreeEnvironmentStringsW(block);
    }
    for (const wchar_t* override_entry : GIT_ENVIRONMENT_OVERRIDES)
    {
        git_environment.insert(git_environment.end(), override_entry,
            override_entry + wcslen(override_entry) + 1);
    }
    git_environment.push_back(L'\0');
}

// Start git and collect its output. timeout is INFINITE for commands that change things
// (stopping them half way could leave the repository half updated) and network commands. A
// non-null cancel stops the process tree when it becomes non-zero. Every command runs in a
// job object, so stopping it also ends the hooks and helpers it started.
static bool run_git(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result, DWORD timeout, const volatile long* cancel)
{
    result = {};

    // quotepath=false keeps non-ASCII paths as UTF-8 instead of octal escapes
    std::string command_line;
    append_quoted_argument(command_line, git_program);
    command_line += " -c core.quotepath=false";
    for (const std::string& arg : args)
    {
        command_line += ' ';
        append_quoted_argument(command_line, arg);
    }
    LOG_DEBUG("git_run cwd='%s' cmd='%s'", repo_path.c_str(), command_line.c_str());

    SECURITY_ATTRIBUTES security = { sizeof(security), nullptr, TRUE };
    HANDLE out_read = nullptr;
    HANDLE out_write = nullptr;
    HANDLE error_read = nullptr;
    HANDLE error_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &security, PIPE_BUFFER_SIZE))
    {
        LOG_ERROR("git_run: CreatePipe failed: %u", (unsigned)GetLastError());
        result.error_output = "CreatePipe failed";
        return false;
    }
    if (!CreatePipe(&error_read, &error_write, &security, PIPE_BUFFER_SIZE))
    {
        LOG_ERROR("git_run: CreatePipe failed: %u", (unsigned)GetLastError());
        CloseHandle(out_read);
        CloseHandle(out_write);
        result.error_output = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(error_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup_info = {};
    startup_info.cb = sizeof(startup_info);
    startup_info.dwFlags = STARTF_USESTDHANDLES;
    startup_info.hStdOutput = out_write;
    startup_info.hStdError = error_write;

    std::vector<wchar_t> wide_command_line = to_wide(command_line);
    std::vector<wchar_t> wide_directory = to_wide(repo_path);
    const wchar_t* directory = repo_path.empty() ? nullptr : wide_directory.data();

    // In a job object, so stopping git also ends what it started (remote helpers, credential
    // managers, hooks). Started suspended to join the job before it can start anything.
    if (git_environment.empty())
    {
        build_git_environment();
    }
    // Not kill-on-close: a daemon git leaves running on purpose (fsmonitor) must survive a
    // normal exit. The job is only terminated on cancel or timeout.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    DWORD creation_flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    if (job != nullptr)
    {
        creation_flags |= CREATE_SUSPENDED;
    }

    PROCESS_INFORMATION process_info = {};
    bool is_created = CreateProcessW(nullptr, wide_command_line.data(), nullptr, nullptr, TRUE,
        creation_flags, git_environment.data(), directory, &startup_info, &process_info) != 0;

    CloseHandle(out_write);
    CloseHandle(error_write);

    if (!is_created)
    {
        LOG_ERROR("git_run: CreateProcess failed: %u (is git in PATH?)", (unsigned)GetLastError());
        CloseHandle(out_read);
        CloseHandle(error_read);
        if (job != nullptr)
        {
            CloseHandle(job);
        }
        result.error_output = "CreateProcess failed";
        return false;
    }
    if (job != nullptr)
    {
        if (!AssignProcessToJobObject(job, process_info.hProcess))
        {
            LOG_WARN("git_run: AssignProcessToJobObject failed: %u", (unsigned)GetLastError());
            CloseHandle(job);
            job = nullptr;
        }
        ResumeThread(process_info.hThread);
    }

    ULONGLONG start_tick = GetTickCount64();
    while (true)
    {
        // Only wait when the pipes were empty: a full pipe would make git wait for us
        size_t read_count = drain_pipe(out_read, result.output) +
            drain_pipe(error_read, result.error_output);
        DWORD wait = WaitForSingleObject(process_info.hProcess,
            read_count > 0 ? 0 : POLL_INTERVAL_MILLISECONDS);
        if (wait == WAIT_OBJECT_0)
        {
            break;
        }
        if (cancel != nullptr && *cancel != 0)
        {
            LOG_INFO("git_run cancelled: cmd='%s'", command_line.c_str());
            if (job != nullptr)
            {
                TerminateJobObject(job, 1);
            }
            else
            {
                TerminateProcess(process_info.hProcess, 1);
            }
            WaitForSingleObject(process_info.hProcess, INFINITE);
            result.is_cancelled = true;
            break;
        }
        if (timeout != INFINITE && GetTickCount64() - start_tick > timeout)
        {
            LOG_WARN("git_run timed out: cmd='%s'", command_line.c_str());
            if (job != nullptr)
            {
                TerminateJobObject(job, 1);
            }
            else
            {
                TerminateProcess(process_info.hProcess, 1);
            }
            WaitForSingleObject(process_info.hProcess, INFINITE);
            break;
        }
    }
    drain_pipe(out_read, result.output);
    drain_pipe(error_read, result.error_output);

    DWORD exit_code = 1;
    GetExitCodeProcess(process_info.hProcess, &exit_code);
    result.exit_code = (int)exit_code;

    CloseHandle(process_info.hProcess);
    CloseHandle(process_info.hThread);
    CloseHandle(out_read);
    CloseHandle(error_read);
    if (job != nullptr)
    {
        CloseHandle(job);
    }

    LOG_DEBUG("git_run exit=%d out='%s' err='%s'", result.exit_code,
        trim_end(result.output).c_str(), trim_end(result.error_output).c_str());
    return result.exit_code == 0 && !result.is_cancelled;
}

bool git_run(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result)
{
    return run_git(repo_path, args, result, QUERY_TIMEOUT_MILLISECONDS, nullptr);
}

// git_run for commands that change the repository: no timeout, since stopping one half way
// (a slow hook, a big checkout, a signing prompt) could leave the repository half updated.
static bool run_long(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result)
{
    return run_git(repo_path, args, result, INFINITE, nullptr);
}

bool git_run_network(const std::string& repo_path, const std::vector<std::string>& args,
    GitResult& result, const volatile long* cancel)
{
    return run_git(repo_path, args, result, INFINITE, cancel);
}

bool git_find_executable(std::string& executable)
{
    GitResult result;
    if (!git_run("", { "--version" }, result))
    {
        LOG_WARN("git_find_executable: git not found in PATH");
        return false;
    }

    LOG_INFO("git_find_executable: %s", trim_end(result.output).c_str());
    executable = "git";
    return true;
}

bool git_get_remotes(const std::string& repo_path, std::vector<std::string>& remotes)
{
    remotes.clear();
    GitResult result;
    if (!git_run(repo_path, { "remote" }, result))
    {
        return false;
    }

    size_t start = 0;
    while (start < result.output.size())
    {
        size_t end = result.output.find('\n', start);
        if (end == std::string::npos)
        {
            end = result.output.size();
        }
        std::string name = trim_end(result.output.substr(start, end - start));
        if (!name.empty())
        {
            remotes.push_back(name);
        }
        start = end + 1;
    }
    return true;
}

bool git_fetch(const std::string& repo_path, const std::string& remote, GitResult& result,
    const volatile long* cancel)
{
    return git_run_network(repo_path, { "fetch", remote }, result, cancel);
}

bool git_pull(const std::string& repo_path, const std::string& remote, GitResult& result,
    const volatile long* cancel)
{
    // Two steps, so Cancel can only stop the download: killing a merge or rebase half way
    // would leave the working tree half updated
    if (!git_fetch(repo_path, remote, result, cancel))
    {
        return false;
    }

    // Integrate like git pull would: rebase when pull.rebase says so, otherwise merge (also
    // when unset, where newer git would refuse a diverged branch), honouring pull.ff
    GitResult config;
    std::string rebase_setting;
    if (git_run(repo_path, { "config", "--get", "pull.rebase" }, config))
    {
        rebase_setting = trim_end(config.output);
    }
    std::string ff_setting;
    if (git_run(repo_path, { "config", "--get", "pull.ff" }, config))
    {
        ff_setting = trim_end(config.output);
    }

    std::vector<std::string> args;
    if (rebase_setting == "true" || rebase_setting == "merges" || rebase_setting == "interactive")
    {
        args = { "rebase" };
        if (rebase_setting == "merges")
        {
            args.push_back("--rebase-merges");
        }
    }
    else
    {
        args = { "merge", "--no-edit" };
        if (ff_setting == "only")
        {
            args.push_back("--ff-only");
        }
        else if (ff_setting == "false")
        {
            args.push_back("--no-ff");
        }
    }
    args.push_back("@{upstream}");
    return run_long(repo_path, args, result);
}

bool git_push(const std::string& repo_path, const std::string& remote,
    const std::string& upstream_branch, GitResult& result, const volatile long* cancel)
{
    // An explicit refspec pushes to the upstream even when its name differs from the branch
    return git_run_network(repo_path, { "push", remote, "HEAD:refs/heads/" + upstream_branch },
        result, cancel);
}

bool git_clone(const std::string& url, const std::string& folder, GitResult& result,
    const volatile long* cancel)
{
    std::vector<wchar_t> wide_folder = to_wide(folder);
    bool did_exist = GetFileAttributesW(wide_folder.data()) != INVALID_FILE_ATTRIBUTES;
    if (git_run_network("", { "clone", "--", url, folder }, result, cancel))
    {
        return true;
    }

    // A killed clone can't clean up after itself; remove the folder it was creating so a
    // retry doesn't fail on "already exists". Never a folder that was there before.
    if (!did_exist)
    {
        std::error_code error;
        std::filesystem::remove_all(std::filesystem::path(wide_folder.data()), error);
        if (error)
        {
            LOG_WARN("git_clone: could not remove '%s': %s", folder.c_str(),
                error.message().c_str());
        }
    }
    return false;
}

bool git_publish(const std::string& repo_path, const std::string& remote,
    const std::string& branch, GitResult& result, const volatile long* cancel)
{
    return git_run_network(repo_path, { "push", "-u", remote, branch }, result, cancel);
}

static bool run_with_pathspec(const std::string& repo_path, std::vector<std::string> args,
    const std::vector<std::string>& paths, GitResult& result);

// The files Git keeps in its directory while each operation is in progress
struct OperationMarker
{
    const char* git_path;
    RepoOperation operation;
};

constexpr OperationMarker OPERATION_MARKERS[] = {
    { "rebase-merge", RepoOperation::REBASE },
    { "rebase-apply", RepoOperation::REBASE },
    { "MERGE_HEAD", RepoOperation::MERGE },
    { "CHERRY_PICK_HEAD", RepoOperation::CHERRY_PICK },
    { "REVERT_HEAD", RepoOperation::REVERT },
};

RepoOperation git_get_operation(const std::string& repo_path)
{
    GitResult result;
    if (!git_run(repo_path, { "rev-parse", "--absolute-git-dir" }, result))
    {
        return RepoOperation::NONE;
    }

    std::string git_dir = trim_end(result.output);
    for (const OperationMarker& marker : OPERATION_MARKERS)
    {
        std::string path = git_dir + "/" + marker.git_path;
        if (GetFileAttributesW(to_wide(path).data()) != INVALID_FILE_ATTRIBUTES)
        {
            return marker.operation;
        }
    }
    return RepoOperation::NONE;
}

bool git_mark_resolved(const std::string& repo_path, const std::vector<std::string>& paths,
    GitResult& result)
{
    return run_with_pathspec(repo_path, { "add" }, paths, result);
}

bool git_continue_operation(const std::string& repo_path, RepoOperation operation,
    GitResult& result)
{
    // core.editor=true: take the prepared message instead of opening an editor nobody sees
    switch (operation)
    {
        case RepoOperation::NONE:
            result = {};
            result.error_output = "Nothing to continue.";
            return false;
        case RepoOperation::MERGE:
            return run_long(repo_path, { "commit", "--no-edit" }, result);
        case RepoOperation::REBASE:
            return run_long(repo_path, { "-c", "core.editor=true", "rebase", "--continue" },
                result);
        case RepoOperation::CHERRY_PICK:
            return run_long(repo_path, { "-c", "core.editor=true", "cherry-pick", "--continue" },
                result);
        case RepoOperation::REVERT:
            return run_long(repo_path, { "-c", "core.editor=true", "revert", "--continue" },
                result);
    }
    return false;
}

bool git_abort_operation(const std::string& repo_path, RepoOperation operation,
    GitResult& result)
{
    switch (operation)
    {
        case RepoOperation::NONE:
            result = {};
            result.error_output = "Nothing to abort.";
            return false;
        case RepoOperation::MERGE:
            return run_long(repo_path, { "merge", "--abort" }, result);
        case RepoOperation::REBASE:
            return run_long(repo_path, { "rebase", "--abort" }, result);
        case RepoOperation::CHERRY_PICK:
            return run_long(repo_path, { "cherry-pick", "--abort" }, result);
        case RepoOperation::REVERT:
            return run_long(repo_path, { "revert", "--abort" }, result);
    }
    return false;
}

bool git_pick_remote(const RepoSnapshot& snapshot, std::string& remote,
    std::string& upstream_branch)
{
    remote.clear();
    upstream_branch.clear();
    const std::string& upstream = snapshot.head.upstream;
    if (!upstream.empty())
    {
        // Remote names may contain '/': take the longest one the upstream starts with
        for (const std::string& name : snapshot.remotes)
        {
            bool is_prefix = upstream.size() > name.size() + 1 &&
                upstream.compare(0, name.size(), name) == 0 && upstream[name.size()] == '/';
            if (is_prefix && name.size() > remote.size())
            {
                remote = name;
            }
        }
        if (remote.empty())
        {
            return false;
        }
        upstream_branch = upstream.substr(remote.size() + 1);
        return true;
    }

    for (const std::string& name : snapshot.remotes)
    {
        if (name == "origin")
        {
            remote = name;
            return true;
        }
    }
    if (snapshot.remotes.size() == 1)
    {
        remote = snapshot.remotes[0];
        return true;
    }
    return false;
}

bool git_get_repo_root(const std::string& path, std::string& root)
{
    GitResult result;
    if (!git_run(path, { "rev-parse", "--show-toplevel" }, result))
    {
        LOG_WARN("git_get_repo_root: '%s' is not in a work tree", path.c_str());
        return false;
    }

    // Resolve before trimming slashes: "C:" alone means the current directory on drive C
    std::string top_level = to_backslashes(trim_end(result.output));
    std::string resolved_top_level = to_backslashes(resolve_path(top_level));
    std::string normalized_path = to_backslashes(resolve_path(path));
    while (!resolved_top_level.empty() && resolved_top_level.back() == '\\')
    {
        resolved_top_level.pop_back();
    }
    while (!top_level.empty() && top_level.back() == '\\')
    {
        top_level.pop_back();
    }
    while (!normalized_path.empty() && normalized_path.back() == '\\')
    {
        normalized_path.pop_back();
    }

    if (_stricmp(resolved_top_level.c_str(), normalized_path.c_str()) != 0)
    {
        LOG_WARN("git_get_repo_root: '%s' is a subfolder of '%s'",
            normalized_path.c_str(), top_level.c_str());
        return false;
    }

    root = top_level;
    return true;
}

bool git_get_current_branch(const std::string& repo_path, std::string& branch)
{
    // symbolic-ref works on a repository with no commits, where rev-parse fails
    GitResult result;
    if (!git_run(repo_path, { "symbolic-ref", "--short", "HEAD" }, result))
    {
        LOG_WARN("git_get_current_branch: detached HEAD or error (exit=%d)", result.exit_code);
        return false;
    }

    branch = trim_end(result.output);
    return true;
}

// Search only the first count entries (the local branches).
static bool has_branch_named(const std::vector<BranchInfo>& branches, size_t count,
    const std::string& name)
{
    for (size_t i = 0; i < count; ++i)
    {
        if (_stricmp(branches[i].name.c_str(), name.c_str()) == 0)
        {
            return true;
        }
    }
    return false;
}

bool git_get_branches(const std::string& repo_path, std::vector<BranchInfo>& branches)
{
    branches.clear();

    // One process for local and remote branches; tab-separated, since branch names can't hold
    // tabs. Detached HEAD has no ref here, so it never shows up as a branch.
    GitResult refs;
    if (!git_run(repo_path, { "for-each-ref",
        "--format=%(HEAD)%09%(refname)%09%(upstream:short)", "refs/heads", "refs/remotes" },
        refs))
    {
        LOG_WARN("git_get_branches: for-each-ref failed");
        return false;
    }
    std::vector<std::string> remotes;
    git_get_remotes(repo_path, remotes);

    constexpr const char* LOCAL_PREFIX = "refs/heads/";
    constexpr const char* REMOTE_PREFIX = "refs/remotes/";
    std::vector<std::string> remote_lines;
    for (const std::string& line : split(refs.output, '\n'))
    {
        std::vector<std::string> fields = split(line, '\t');
        if (fields.size() < 2)
        {
            continue;
        }
        if (starts_with(fields[1], REMOTE_PREFIX))
        {
            remote_lines.push_back(fields[1].substr(strlen(REMOTE_PREFIX)));
            continue;
        }
        if (!starts_with(fields[1], LOCAL_PREFIX))
        {
            continue;
        }

        BranchInfo branch;
        branch.is_current = fields[0] == "*";
        branch.name = fields[1].substr(strlen(LOCAL_PREFIX));
        branch.upstream = fields.size() > 2 ? fields[2] : "";
        branch.location = branch.upstream.empty() ? BranchLocation::LOCAL :
            BranchLocation::LOCAL_AND_REMOTE;
        branches.push_back(branch);
    }
    size_t local_count = branches.size();

    // Remote branches with no local counterpart are listed as remote-only. The remote's name
    // may contain '/': split at the longest known remote name.
    for (const std::string& name : remote_lines)
    {
        std::string remote;
        for (const std::string& candidate : remotes)
        {
            bool is_prefix = name.size() > candidate.size() + 1 &&
                name.compare(0, candidate.size(), candidate) == 0 && name[candidate.size()] == '/';
            if (is_prefix && candidate.size() > remote.size())
            {
                remote = candidate;
            }
        }
        if (remote.empty())
        {
            continue;
        }

        std::string local_name = name.substr(remote.size() + 1);
        if (local_name == "HEAD" || has_branch_named(branches, local_count, local_name))
        {
            continue;
        }

        BranchInfo branch;
        branch.name = name;
        branch.location = BranchLocation::REMOTE;
        branches.push_back(branch);
    }
    return true;
}

bool git_checkout_branch(const std::string& repo_path, const std::string& name,
    bool is_remote, GitResult& result)
{
    if (!is_remote)
    {
        return run_long(repo_path, { "switch", name }, result);
    }

    // "origin/feature/x" becomes local "feature/x" tracking it. The remote's name may hold
    // '/' (git's own --track would cut at the first one): split at the longest known remote.
    std::vector<std::string> remotes;
    git_get_remotes(repo_path, remotes);
    std::string remote;
    for (const std::string& candidate : remotes)
    {
        bool is_prefix = name.size() > candidate.size() + 1 &&
            name.compare(0, candidate.size(), candidate) == 0 && name[candidate.size()] == '/';
        if (is_prefix && candidate.size() > remote.size())
        {
            remote = candidate;
        }
    }
    size_t cut = !remote.empty() ? remote.size() : name.find('/');
    std::string local_name = cut != std::string::npos ? name.substr(cut + 1) : name;
    return run_long(repo_path, { "switch", "-c", local_name, "--track", name }, result);
}

bool git_create_branch(const std::string& repo_path, const std::string& name,
    GitResult& result)
{
    return run_long(repo_path, { "switch", "-c", name }, result);
}

bool git_delete_branch(const std::string& repo_path, const std::string& name,
    GitResult& result)
{
    return run_long(repo_path, { "branch", "-d", name }, result);
}

bool git_commit(const std::string& repo_path, const std::string& summary,
    const std::string& description, GitResult& result)
{
    std::vector<std::string> args = { "commit", "-m", summary };
    if (!description.empty())
    {
        args.push_back("-m");
        args.push_back(description);
    }
    return run_long(repo_path, args, result);
}

// Write paths NUL-separated to a new temp file for --pathspec-from-file, which avoids the
// 32 KB command-line limit. Returns false if the file couldn't be written.
static bool write_pathspec_file(const std::vector<std::string>& paths, std::string& file_path)
{
    wchar_t temp_dir[MAX_PATH] = {};
    wchar_t temp_file[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, temp_dir) == 0 ||
        GetTempFileNameW(temp_dir, L"sur", 0, temp_file) == 0)
    {
        return false;
    }

    FILE* file = nullptr;
    if (_wfopen_s(&file, temp_file, L"wb") != 0 || file == nullptr)
    {
        return false;
    }
    for (const std::string& path : paths)
    {
        fwrite(path.c_str(), 1, path.size() + 1, file); // includes the NUL
    }
    fclose(file);
    file_path = to_utf8(temp_file);
    return true;
}

static void delete_file(const std::string& path)
{
    DeleteFileW(to_wide(path).data());
}

// Write text to a new temporary file. Returns false if it can't be written.
static bool write_temp_file(const std::string& text, std::string& file_path)
{
    wchar_t temp_dir[MAX_PATH] = {};
    wchar_t temp_file[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, temp_dir) == 0 ||
        GetTempFileNameW(temp_dir, L"sur", 0, temp_file) == 0)
    {
        return false;
    }

    FILE* file = nullptr;
    if (_wfopen_s(&file, temp_file, L"wb") != 0 || file == nullptr)
    {
        return false;
    }
    bool is_written = fwrite(text.data(), 1, text.size(), file) == text.size();
    fclose(file);
    file_path = to_utf8(temp_file);
    if (!is_written)
    {
        delete_file(file_path);
    }
    return is_written;
}

// Stage a patch (from git_build_partial_patch) without touching the working tree.
static bool apply_to_index(const std::string& repo_path, const std::string& patch,
    GitResult& result)
{
    std::string patch_file;
    if (!write_temp_file(patch, patch_file))
    {
        result = {};
        result.error_output = "Could not write the selected lines to a patch file.";
        return false;
    }
    bool is_applied = run_long(repo_path, { "apply", "--cached", "--recount",
        "--whitespace=nowarn", patch_file }, result);
    delete_file(patch_file);
    return is_applied;
}

// Whether line index is followed by "\ No newline at end of file".
static bool has_no_newline_marker(const std::string& diff, const std::vector<DiffLine>& lines,
    size_t index)
{
    return index + 1 < lines.size() && lines[index + 1].length > 0 &&
        diff[lines[index + 1].start] == '\\';
}

// Whether a kept added line follows index in the same hunk.
static bool has_kept_addition_after(const std::vector<DiffLine>& lines,
    const std::vector<char>& is_excluded, size_t index)
{
    for (size_t i = index + 1; i < lines.size(); ++i)
    {
        if (lines[i].kind == DiffLineKind::HUNK || lines[i].kind == DiffLineKind::HEADER)
        {
            return false;
        }
        bool is_kept = i >= is_excluded.size() || is_excluded[i] == 0;
        if (lines[i].kind == DiffLineKind::ADDED && is_kept)
        {
            return true;
        }
    }
    return false;
}

bool git_build_partial_patch(const std::string& diff, const std::vector<DiffLine>& lines,
    const std::vector<char>& is_excluded, std::string& patch)
{
    patch.clear();
    std::string header;
    std::string hunk;
    bool is_in_hunk = false;
    bool has_selected_change = false; // in the current hunk
    bool has_any_change = false;
    bool was_line_kept = true; // for "\ No newline at end of file", which follows its line

    for (size_t i = 0; i < lines.size(); ++i)
    {
        const DiffLine& line = lines[i];
        std::string text = diff.substr(line.start, line.length) + "\n";
        bool is_line_excluded = i < is_excluded.size() && is_excluded[i] != 0;
        switch (line.kind)
        {
            case DiffLineKind::HEADER:
                if (!is_in_hunk)
                {
                    header += text;
                }
                break;

            case DiffLineKind::HUNK:
                if (has_selected_change)
                {
                    patch += hunk;
                }
                hunk = text;
                is_in_hunk = true;
                has_selected_change = false;
                was_line_kept = true;
                break;

            case DiffLineKind::ADDED:
                was_line_kept = !is_line_excluded;
                if (!is_line_excluded)
                {
                    hunk += text;
                    has_selected_change = true;
                    has_any_change = true;
                }
                break;

            case DiffLineKind::REMOVED:
                was_line_kept = true;
                if (is_line_excluded && has_no_newline_marker(diff, lines, i) &&
                    has_kept_addition_after(lines, is_excluded, i))
                {
                    // The kept old last line had no newline, and kept additions follow it:
                    // as context they would be glued onto it. Remove it and add it back with
                    // a newline instead.
                    hunk += text;
                    hunk += diff.substr(lines[i + 1].start, lines[i + 1].length) + "\n";
                    hunk += "+" + text.substr(1);
                    has_selected_change = true;
                    has_any_change = true;
                    ++i; // the marker is written
                }
                else if (is_line_excluded)
                {
                    hunk += " " + text.substr(1); // kept in the file: context
                }
                else
                {
                    hunk += text;
                    has_selected_change = true;
                    has_any_change = true;
                }
                break;

            case DiffLineKind::CONTEXT:
                if (text[0] != '\\' || was_line_kept)
                {
                    hunk += text;
                }
                was_line_kept = true;
                break;
        }
    }
    if (has_selected_change)
    {
        patch += hunk;
    }

    if (!has_any_change)
    {
        patch.clear();
        return false;
    }
    patch = header + patch;
    return true;
}

bool git_commit_paths(const std::string& repo_path, const std::vector<std::string>& paths,
    const std::vector<std::string>& patches, const std::string& summary,
    const std::string& description, bool is_amend, GitResult& result)
{
    // Index back to HEAD, or empty for a repository with no commits yet
    if (run_long(repo_path, { "rev-parse", "--verify", "-q", "HEAD" }, result))
    {
        if (!run_long(repo_path, { "reset", "-q" }, result))
        {
            return false;
        }
    }
    else if (!run_long(repo_path, { "read-tree", "--empty" }, result))
    {
        return false;
    }

    if (!paths.empty())
    {
        std::string pathspec_file;
        if (!write_pathspec_file(paths, pathspec_file))
        {
            result = {};
            result.error_output = "Could not write the list of files to commit.";
            return false;
        }
        bool is_added = run_long(repo_path, { "--literal-pathspecs", "add", "-A",
            "--pathspec-from-file=" + pathspec_file, "--pathspec-file-nul" }, result);
        delete_file(pathspec_file);
        if (!is_added)
        {
            return false;
        }
    }

    for (const std::string& patch : patches)
    {
        if (!apply_to_index(repo_path, patch, result))
        {
            return false;
        }
    }

    if (!is_amend)
    {
        return git_commit(repo_path, summary, description, result);
    }
    std::vector<std::string> args = { "commit", "--amend", "-m", summary };
    if (!description.empty())
    {
        args.push_back("-m");
        args.push_back(description);
    }
    return run_long(repo_path, args, result);
}

bool git_get_last_commit(const std::string& repo_path, std::string& message, bool& is_pushed)
{
    GitResult result;
    if (!git_run(repo_path, { "log", "-1", "--format=%B" }, result))
    {
        return false;
    }
    message = trim_end(result.output);

    is_pushed = git_run(repo_path, { "branch", "-r", "--contains", "HEAD" }, result) &&
        !trim_end(result.output).empty();
    return true;
}

// Run "git <command...> --pathspec-from-file=<temp> --pathspec-file-nul" for paths.
static bool run_with_pathspec(const std::string& repo_path, std::vector<std::string> args,
    const std::vector<std::string>& paths, GitResult& result)
{
    std::string pathspec_file;
    if (!write_pathspec_file(paths, pathspec_file))
    {
        result = {};
        result.error_output = "Could not write the list of files.";
        return false;
    }
    args.insert(args.begin(), "--literal-pathspecs");
    args.push_back("--pathspec-from-file=" + pathspec_file);
    args.push_back("--pathspec-file-nul");
    bool is_ok = run_long(repo_path, args, result);
    delete_file(pathspec_file);
    return is_ok;
}

static bool delete_worktree_file(const std::string& repo_path, const std::string& path,
    GitResult& result)
{
    std::string full_path = repo_path + "\\" + to_backslashes(path);
    if (!DeleteFileW(to_wide(full_path).data()) && GetLastError() != ERROR_FILE_NOT_FOUND)
    {
        result = {};
        result.error_output = "Could not delete " + path;
        return false;
    }
    return true;
}

bool git_discard(const std::string& repo_path, const std::vector<FileStatus>& files,
    GitResult& result)
{
    result = {};
    std::vector<std::string> tracked;
    for (const FileStatus& file : files)
    {
        if (file.index_status == '?' && file.worktree_status == '?')
        {
            if (!delete_worktree_file(repo_path, file.path, result))
            {
                return false;
            }
            continue;
        }
        tracked.push_back(file.path);
        if (!file.old_path.empty())
        {
            tracked.push_back(file.old_path);
        }
    }
    if (tracked.empty())
    {
        return true;
    }

    GitResult head_check;
    if (run_long(repo_path, { "rev-parse", "--verify", "-q", "HEAD" }, head_check))
    {
        // Paths missing from HEAD (newly added files) are removed from index and disk
        return run_with_pathspec(repo_path, { "restore", "--source=HEAD", "--staged",
            "--worktree" }, tracked, result);
    }

    // No commits yet: everything tracked is a new file
    if (!run_with_pathspec(repo_path, { "rm", "-q", "--cached", "-f" }, tracked, result))
    {
        return false;
    }
    for (const std::string& path : tracked)
    {
        if (!delete_worktree_file(repo_path, path, result))
        {
            return false;
        }
    }
    return true;
}

bool git_stash_push(const std::string& repo_path, GitResult& result)
{
    if (!run_long(repo_path, { "stash", "push", "--include-untracked" }, result))
    {
        return false;
    }

    // git exits 0 with this message when there is nothing to stash
    if (starts_with(trim_end(result.output), "No local changes to save"))
    {
        result.error_output = trim_end(result.output);
        result.exit_code = 1;
        return false;
    }
    return true;
}

// "On main: msg" or "WIP on main: abc subject" -> "main"; empty if neither.
static std::string stash_branch(const std::string& subject)
{
    size_t start = 0;
    if (starts_with(subject, "On "))
    {
        start = strlen("On ");
    }
    else if (starts_with(subject, "WIP on "))
    {
        start = strlen("WIP on ");
    }
    else
    {
        return "";
    }
    size_t colon = subject.find(':', start);
    return colon == std::string::npos ? "" : subject.substr(start, colon - start);
}

bool git_get_stashes(const std::string& repo_path, std::vector<StashInfo>& stashes)
{
    stashes.clear();
    GitResult result;
    if (!git_run(repo_path, { "stash", "list", "--format=%gd%x1f%s" }, result))
    {
        return false;
    }

    for (const std::string& line : split(result.output, '\n'))
    {
        std::vector<std::string> fields = split(line, LOG_FIELD_SEPARATOR);
        if (fields.size() < 2)
        {
            continue;
        }
        StashInfo stash;
        stash.ref = fields[0];
        stash.subject = fields[1];
        stash.branch = stash_branch(stash.subject);
        stashes.push_back(stash);
    }
    return true;
}

bool git_get_stash_diff(const std::string& repo_path, const std::string& ref, std::string& diff)
{
    // --include-untracked needs git 2.32; fall back to tracked changes only
    GitResult result;
    std::vector<std::string> args = { "stash", "show", "-p" };
    add_plain_diff_options(args);
    args.push_back("--include-untracked");
    args.push_back(ref);
    if (!git_run(repo_path, args, result))
    {
        args.erase(args.end() - 2);
        if (!git_run(repo_path, args, result))
        {
            return false;
        }
    }
    diff = result.output;
    return !diff.empty();
}

bool git_stash_pop(const std::string& repo_path, const std::string& ref, GitResult& result)
{
    return run_long(repo_path, { "stash", "pop", ref }, result);
}

bool git_stash_drop(const std::string& repo_path, const std::string& ref, GitResult& result)
{
    return run_long(repo_path, { "stash", "drop", ref }, result);
}

bool git_get_log(const std::string& repo_path, std::vector<CommitInfo>& commits)
{
    commits.clear();

    char max_count[32];
    snprintf(max_count, sizeof(max_count), "--max-count=%d", MAX_LOG_COMMITS);

    GitResult result;
    // Topological order: the graph needs every commit after its children
    if (!git_run(repo_path, { "log", max_count, "--topo-order",
        "--format=%h%x1f%H%x1f%P%x1f%an%x1f%ar%x1f%s" }, result))
    {
        LOG_WARN("git_get_log failed (exit=%d): %s", result.exit_code,
            trim_end(result.error_output).c_str());
        return false;
    }

    for (const std::string& line : split(result.output, '\n'))
    {
        std::vector<std::string> fields = split(line, LOG_FIELD_SEPARATOR);
        if (fields.size() < LOG_FIELD_COUNT)
        {
            continue;
        }

        CommitInfo commit;
        commit.hash = fields[0];
        commit.full_hash = fields[1];
        for (const std::string& parent : split(fields[2], ' '))
        {
            if (!parent.empty())
            {
                commit.parents.push_back(parent);
            }
        }
        commit.author = fields[3];
        commit.date = fields[4];
        commit.subject = fields[5];
        commits.push_back(commit);
    }
    return true;
}

// Parse "git show --name-status -z" output: a status token ("M", "A", "D", "R100", ...)
// followed by one path, or two (old, new) for renames and copies.
static void parse_name_status(const std::string& output, std::vector<FileStatus>& files)
{
    std::vector<std::string> tokens = split(output, '\0');
    size_t i = 0;
    while (i < tokens.size())
    {
        const std::string& status = tokens[i];
        ++i;
        if (status.empty() || i >= tokens.size())
        {
            continue;
        }

        FileStatus file;
        file.index_status = status[0];
        if (status[0] == 'R' || status[0] == 'C')
        {
            if (i + 1 >= tokens.size())
            {
                break;
            }
            file.old_path = tokens[i];
            file.path = tokens[i + 1];
            i += 2;
        }
        else
        {
            file.path = tokens[i];
            ++i;
        }
        files.push_back(file);
    }
}

bool git_get_commit_details(const std::string& repo_path, const std::string& hash,
    CommitDetails& details)
{
    details = {};
    GitResult result;
    if (!git_run(repo_path, { "show", "-s", "--date=format:%Y-%m-%d %H:%M",
        "--format=%H%x1f%an%x1f%ae%x1f%ad%x1f%B", hash }, result))
    {
        return false;
    }

    std::vector<std::string> fields = split(result.output, LOG_FIELD_SEPARATOR);
    if (fields.size() < DETAILS_FIELD_COUNT)
    {
        return false;
    }
    details.full_hash = fields[0];
    details.author = fields[1];
    details.email = fields[2];
    details.date = fields[3];
    details.message = trim_end(fields[4]);

    if (git_run(repo_path, { "show", "--format=", "--name-status", "-z", "-M",
        "--diff-merges=first-parent", hash }, result))
    {
        parse_name_status(result.output, details.files);
    }
    return true;
}

bool git_get_commit_file_diff(const std::string& repo_path, const std::string& hash,
    const FileStatus& file, std::string& diff)
{
    std::vector<std::string> args = { "--literal-pathspecs", "show", "--format=", "-M",
        "--diff-merges=first-parent" };
    add_plain_diff_options(args);
    args.push_back(hash);
    args.push_back("--");
    args.push_back(file.path);
    if (!file.old_path.empty())
    {
        args.push_back(file.old_path);
    }

    GitResult result;
    if (!git_run(repo_path, args, result) || result.output.empty())
    {
        return false;
    }
    diff = result.output;
    return true;
}

// The text after the first count space-separated fields. Returns false if there are fewer.
static bool text_after_fields(const std::string& entry, int count, std::string& rest)
{
    size_t position = 0;
    for (int i = 0; i < count; ++i)
    {
        position = entry.find(' ', position);
        if (position == std::string::npos)
        {
            return false;
        }
        ++position;
    }
    rest = entry.substr(position);
    return true;
}

// Porcelain v2 writes '.' for "unchanged"; FileStatus uses ' ' like v1.
static char status_char(char c)
{
    return c == '.' ? ' ' : c;
}

static void parse_branch_header(const std::string& entry, BranchStatus& branch)
{
    if (starts_with(entry, "# branch.head "))
    {
        branch.name = entry.substr(strlen("# branch.head "));
        if (branch.name == "(detached)")
        {
            branch.name.clear();
        }
    }
    else if (starts_with(entry, "# branch.upstream "))
    {
        branch.upstream = entry.substr(strlen("# branch.upstream "));
    }
    else if (starts_with(entry, "# branch.ab "))
    {
        // "+<ahead> -<behind>"
        if (sscanf_s(entry.c_str() + strlen("# branch.ab "), "+%d -%d",
            &branch.ahead, &branch.behind) != 2)
        {
            branch.ahead = 0;
            branch.behind = 0;
        }
    }
}

bool git_get_status(const std::string& repo_path, BranchStatus& branch,
    std::vector<FileStatus>& files)
{
    branch = {};
    files.clear();

    // v2 with -z: NUL-separated, paths never quoted, branch headers first. A rename or copy
    // entry is followed by its original path as the next NUL-separated piece.
    GitResult result;
    if (!git_run(repo_path, { "status", "--porcelain=v2", "-z", "--branch", "-u" }, result))
    {
        LOG_WARN("git_get_status failed (exit=%d): %s", result.exit_code,
            trim_end(result.error_output).c_str());
        return false;
    }

    std::vector<std::string> entries = split(result.output, '\0');
    size_t i = 0;
    while (i < entries.size())
    {
        const std::string& entry = entries[i];
        ++i;
        if (entry.size() < STATUS_V2_MIN_ENTRY)
        {
            continue;
        }

        FileStatus file;
        switch (entry[0])
        {
            case '#':
                parse_branch_header(entry, branch);
                continue;

            case '1':
                if (!text_after_fields(entry, ORDINARY_FIELDS, file.path))
                {
                    continue;
                }
                break;

            case '2':
                if (!text_after_fields(entry, RENAME_FIELDS, file.path) || i >= entries.size())
                {
                    continue;
                }
                file.old_path = entries[i];
                ++i;
                break;

            case 'u':
                if (!text_after_fields(entry, UNMERGED_FIELDS, file.path))
                {
                    continue;
                }
                file.is_conflicted = true;
                break;

            case '?':
                file.index_status = '?';
                file.worktree_status = '?';
                file.path = entry.substr(2);
                files.push_back(file);
                continue;

            default:
                continue; // '!' ignored files, or anything newer than this parser
        }

        file.index_status = status_char(entry[2]);
        file.worktree_status = status_char(entry[3]);
        files.push_back(file);
    }
    return true;
}

bool git_get_status(const std::string& repo_path, std::vector<FileStatus>& files)
{
    BranchStatus branch;
    return git_get_status(repo_path, branch, files);
}

bool git_get_diff(const std::string& repo_path, const FileStatus& file, std::string& diff)
{
    GitResult result;

    if (file.index_status == '?' && file.worktree_status == '?')
    {
        // --no-index exits 1 whenever the files differ, which is always here
        std::vector<std::string> args = { "diff", "--no-index" };
        add_plain_diff_options(args);
        args.push_back("--");
        args.push_back("/dev/null");
        args.push_back(file.path);
        git_run(repo_path, args, result);
        if (!result.output.empty())
        {
            diff = result.output;
        }
        else if (!result.error_output.empty())
        {
            diff = result.error_output;
        }
        else
        {
            diff = "(empty file)";
        }
        return true;
    }

    // Working tree against HEAD: staged and unstaged changes together, which is what a
    // checkbox commit records. A rename passes both paths so it shows as one.
    std::vector<std::string> args = { "--literal-pathspecs", "diff", "-M" };
    add_plain_diff_options(args);
    size_t base_index = args.size();
    args.push_back("HEAD");
    args.push_back("--");
    args.push_back(file.path);
    if (!file.old_path.empty())
    {
        args.push_back(file.old_path);
    }
    if (!git_run(repo_path, args, result))
    {
        // No HEAD yet: compare with the empty tree instead
        args[base_index] = EMPTY_TREE_HASH;
        git_run(repo_path, args, result);
    }
    if (result.exit_code == 0 && !result.output.empty())
    {
        diff = result.output;
        return true;
    }

    LOG_WARN("git_get_diff produced no output for '%s' (exit=%d err='%s')",
        file.path.c_str(), result.exit_code, trim_end(result.error_output).c_str());
    return false;
}

static bool starts_with_three(const char* start, const char* end, char c)
{
    return end - start > 2 && start[0] == c && start[1] == c && start[2] == c;
}

static DiffLineKind classify_diff_line(const char* start, const char* end)
{
    char first = start < end ? start[0] : ' ';
    bool is_file_header = starts_with_three(start, end, '+') || starts_with_three(start, end, '-');
    if (first == '+' && !is_file_header)
    {
        return DiffLineKind::ADDED;
    }
    if (first == '-' && !is_file_header)
    {
        return DiffLineKind::REMOVED;
    }
    if (first == '@')
    {
        return DiffLineKind::HUNK;
    }
    if (is_file_header || first == 'd' || first == 'i' || first == 'B' || first == 'n' ||
        first == 's' || first == 'r')
    {
        return DiffLineKind::HEADER; // also "new file mode", "similarity", "rename from"
    }
    return DiffLineKind::CONTEXT;
}

void git_parse_diff_lines(const std::string& diff, std::vector<DiffLine>& lines,
    int& max_columns)
{
    lines.clear();
    max_columns = 0;
    const char* text = diff.c_str();
    int size = (int)diff.size();
    int start = 0;
    bool is_in_hunk = false;
    while (start < size)
    {
        int end = start;
        int columns = 0;
        while (end < size && text[end] != '\n')
        {
            columns += text[end] == '\t' ? DIFF_TAB_COLUMNS : 1;
            ++end;
        }

        DiffLine line;
        line.start = start;
        line.length = end - start;
        line.kind = classify_diff_line(text + start, text + end);
        // Inside a hunk only the first character counts: "+++x" is an added "++x", not a
        // file header. A new file's "diff " line ends the hunk (stash diffs hold several).
        if (is_in_hunk)
        {
            bool is_next_file = line.length >= DIFF_FILE_PREFIX_LENGTH &&
                strncmp(text + start, DIFF_FILE_PREFIX, DIFF_FILE_PREFIX_LENGTH) == 0;
            char first = line.length > 0 ? text[start] : ' ';
            if (is_next_file)
            {
                line.kind = DiffLineKind::HEADER;
                is_in_hunk = false;
            }
            else if (first == '+')
            {
                line.kind = DiffLineKind::ADDED;
            }
            else if (first == '-')
            {
                line.kind = DiffLineKind::REMOVED;
            }
            else if (first != '@')
            {
                line.kind = DiffLineKind::CONTEXT;
            }
        }
        is_in_hunk = is_in_hunk || line.kind == DiffLineKind::HUNK;
        lines.push_back(line);
        if (columns > max_columns)
        {
            max_columns = columns;
        }
        start = end + 1;
    }
}

bool git_load_snapshot(const std::string& repo_path, RepoSnapshot& snapshot)
{
    // One status call gives files, branch, upstream and ahead/behind
    snapshot = {};
    if (!git_get_status(repo_path, snapshot.head, snapshot.files))
    {
        return false;
    }

    if (!git_get_branches(repo_path, snapshot.branches))
    {
        snapshot.branches.clear();
    }
    if (!git_get_log(repo_path, snapshot.commits))
    {
        snapshot.commits.clear(); // normal for a repository with no commits yet
    }
    graph_build(snapshot.commits, snapshot.graph, snapshot.graph_lanes);
    if (!git_get_stashes(repo_path, snapshot.stashes))
    {
        snapshot.stashes.clear();
    }
    if (!git_get_remotes(repo_path, snapshot.remotes))
    {
        snapshot.remotes.clear();
    }
    snapshot.operation = git_get_operation(repo_path);

    LOG_INFO("git_load_snapshot: branch='%s' upstream='%s' +%d -%d branches=%d files=%d "
        "commits=%d", snapshot.head.name.c_str(), snapshot.head.upstream.c_str(),
        snapshot.head.ahead, snapshot.head.behind, (int)snapshot.branches.size(),
        (int)snapshot.files.size(), (int)snapshot.commits.size());
    return true;
}

// Known failures by a piece of Git's message, first match wins. Lowercase; matched against the
// lowercased error text.
struct ErrorExplanation
{
    const char* pattern;
    const char* explanation;
};

constexpr ErrorExplanation ERROR_EXPLANATIONS[] = {
    { "authentication failed", "Authentication failed while contacting the remote." },
    { "could not read username", "The remote asked for a username and password. Sign in "
        "with Git's credential manager, then try again." },
    { "terminal prompts disabled", "The remote asked for a username and password. Sign in "
        "with Git's credential manager, then try again." },
    { "permission denied (publickey)", "The remote refused your SSH key." },
    { "repository not found", "The remote repository was not found, or you don't have "
        "access to it." },
    { "could not resolve host", "Could not reach the remote. Check your network connection." },
    { "failed to connect", "Could not reach the remote. Check your network connection." },
    { "has no upstream branch", "This branch has no upstream branch." },
    { "[rejected]", "The remote has commits you don't have. Pull first, then push." },
    { "non-fast-forward", "The remote has commits you don't have. Pull first, then push." },
    { "automatic merge failed", "Pull could not complete because there are merge "
        "conflicts. Finish the merge, then commit." },
    { "conflict", "There are merge conflicts. Finish the merge, then commit." },
    { "would be overwritten", "Your local changes would be overwritten. Commit or stash "
        "them first." },
    { "not fully merged", "The branch has commits that aren't merged anywhere else, so it "
        "wasn't deleted." },
    { "please tell me who you are", "Git doesn't know your name and email yet. Set "
        "user.name and user.email in Git's configuration." },
    { "index.lock", "Another Git process is working in this repository. Wait for it, or "
        "delete .git\\index.lock if none is running." },
    { "nothing to commit", "There is nothing to commit." },
    { "nothing added to commit", "There is nothing to commit." },
};

std::string git_explain_error(const std::string& error_text)
{
    std::string lower = error_text;
    for (char& c : lower)
    {
        c = (char)tolower((unsigned char)c);
    }
    for (const ErrorExplanation& entry : ERROR_EXPLANATIONS)
    {
        if (lower.find(entry.pattern) != std::string::npos)
        {
            return entry.explanation;
        }
    }
    return "";
}

std::string git_error_text(const GitResult& result)
{
    std::string text = trim_end(result.error_output);
    if (text.empty())
    {
        text = trim_end(result.output);
    }
    if (text.empty())
    {
        char exit_text[EXIT_TEXT_SIZE];
        snprintf(exit_text, sizeof(exit_text), "git exited with code %d", result.exit_code);
        text = exit_text;
    }
    return text;
}
