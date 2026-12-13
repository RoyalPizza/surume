# Surume Architecture

## Language and Platform

- C++20, MSVC, built by a plain `build.bat` (no build system).
- Dear ImGui with the Win32 + Direct3D 11 backends.
- Windows 10 and 11 only. No other platforms are planned, so Win32 code lives directly in `main.cpp` with no platform abstraction layer.
- Third-party code: Dear ImGui and tomlc17 (git submodules). Nothing else without a deliberate decision.

## Engineering Principles

- Follow `dev-standards/cpp/cpp.md`: C-style C++ with plain structs and free functions, module prefixes (`git_get_status`), snake_case, Allman braces, no lambdas or member functions, failures returned as `bool` with out parameters, `/W4 /WX`. Exceptions to the standard: no `build.sh` (Windows only), and the debug log keeps its `FILE*` open for the whole run in `log.cpp` instead of reopening it on every write.
- **Performance is a feature.** Design against the targets in `DESIGN.md`. Nothing slow runs on the UI thread, nothing is drawn that isn't visible, and nothing is redrawn when nothing changed.
- Prefer code that is easy to step through in a debugger.
- Keep modules split by responsibility without a framework layer. Use Dear ImGui directly.
- Fixed, application-owned panels; no docking. Styling comes from the `dev-standards/themes` themes in `theme.cpp` (Matsuri default, Graphite, Daylight, Washi), including the Git status and diff colours.
- Prefer machine-readable Git output (`--porcelain`, `-z`, `--format`) over parsing human-oriented text.
- Store preferences under `%APPDATA%\Surume`, never inside repositories. Never store credentials; rely on Git's credential helpers.
- Ship a single executable. Embed small assets (fonts, icon) at build time.

## Modules

- `main.cpp`: entry point and everything Windows-specific: window (with the title bar removed: the GUI draws a title row with the menus and window buttons, and `main.cpp` answers `WM_NCHITTEST` from its layout so dragging, resizing and snap layouts stay Windows' own), D3D11 and ImGui backend setup, the frame loop, folder dialog, Explorer/terminal launch, app-data path. Also app startup and shutdown, and handling of requests from the GUI after each frame.
- `gui`: all Dear ImGui drawing. Reads `AppState` and pushes `Request`s; never runs Git. Entry point `gui_render`.
- `git`: runs Git (`git_run`) and parses its output into the types in `model.hpp`. Pure functions of a repository path; no knowledge of the GUI or jobs.
- `jobs`: the worker thread and job queue. Runs `git` calls off the UI thread and hands results back (`jobs_push`, `jobs_pop_result`).
- `model`: header-only data types and `AppState`.
- `graph`: lays out the History graph (lanes, lines, dots) from the commits' parents. Pure; called by `git_load_snapshot` on the worker, so the GUI only draws.
- `theme`: the themes: Dear ImGui style and colours, Git status colours, the canvas pattern, the Japanese title. `main.cpp` applies a theme and picks its font; `gui` reads `theme_colors()`.
- `persistence`: `settings.toml` and `repositories.toml` via tomlc17.
- `driver`: debug and profile builds only (`SURUME_TOOLS`): plays a UI script against the GUI (see Testing). `main.cpp` calls it before each `ImGui::NewFrame`.
- `log`: debug-only log file (`SURUME_DEBUG`). User-visible results go through `AppState::status_message`.

## Frame Loop

```
wait for input or a job result (MsgWaitForMultipleObjects)
pump window messages
apply finished job results to AppState
gui_render(state)        -- draws, records requests
present
handle requests          -- enqueue jobs, open dialogs
```

The loop blocks until there is something to do, so an idle Surume uses no CPU or GPU. The worker wakes the UI thread when a result is ready. Animations or progress indicators request continuous frames only while they are visible.

## Background Jobs

All Git work runs on **one worker thread** that executes jobs from a queue, one at a time. One thread is enough: Git serializes index changes with `index.lock` anyway, and a single queue keeps ordering obvious and debugging simple.

```
UI thread                          worker thread
---------                          -------------
gui records request
handle_requests: push Job  ----->  pop Job
show busy state                    run git commands
                                   push JobResult
                           <-----  wake UI thread
apply JobResult to AppState
```

Design:

- **Threads and locks are Win32 primitives** (`CreateThread`, `SRWLOCK`, `CONDITION_VARIABLE`). The standard allows neither `std::thread` nor `std::mutex`.
- **A job is plain data:** an `enum class JobKind` (`REFRESH`, `LOAD_DIFF`, `COMMIT`, `CHECKOUT_BRANCH`, `DISCARD`, `STASH`, `FETCH`, `PULL`, `PUSH`, `PUBLISH`, ...), the repository path, and kind-specific inputs (paths, message, patch). The worker dispatches with a `switch` on the kind.
- **A result is plain data:** the job kind, a success flag, the parsed output (a status snapshot, a diff, a log), and Git's error text. The UI thread applies results; the worker never touches `AppState`.
- **Stale results are dropped.** Each job carries the repository path and a generation number. If the user switched repositories or a newer refresh was queued, older results are ignored.
- **Refreshes coalesce.** Queuing a refresh while one is waiting replaces it instead of adding another.
- **Mutations are exclusive.** While a mutating job (commit, checkout, pull, push, stash, discard) runs, the GUI disables other mutating actions and shows what is running. Read-only views stay usable.
- **Network jobs can be cancelled.** They go through `git_run_network`: no timeout, and the process runs in a job object, so `jobs_cancel_network` (the Cancel button, and `jobs_stop` at exit) ends git and every helper it started. Commands that change the repository have no timeout and no cancel (stopping a commit, checkout or rebase half way could leave it half updated). Read-only queries stop after 60 seconds.
- **Every mutation ends with a refresh** of status, branches, and log.

## Application State

`AppState` is split by who writes it:

- **Repository snapshot:** branch, branches, upstream and ahead/behind, changed files, commits. Written only by applying refresh results; replaced wholesale, never patched by the GUI.
- **Commit selection:** checkbox state per path, selected lines per partially ticked file, summary, description, amend flag. Written by the GUI; survives refreshes by matching on path.
- **View state:** active tab, selected file or commit, loaded diff, filter text, splitter width.
- **Requests and jobs:** pending requests from the GUI, the running job, and the busy flag.
- **Settings and recent repositories:** loaded at startup, saved when changed.

## Git Command Execution

Every command goes through `git_run`:

- Argument vector, quoted with the Windows command-line rules; no shell.
- `CreateProcessW` with UTF-8 to UTF-16 conversion; output is kept as UTF-8.
- `-c core.quotepath=false` on every command so paths stay readable UTF-8.
- Captured stdout, stderr, and exit code in a `GitResult`.
- Every command runs in a job object (not kill-on-close, so a daemon like fsmonitor survives), so a timeout or cancel ends the hooks and helpers it started too.
- Output pipes are 1 MB and drained without waiting while data flows; a 10 MB diff arrives in about 0.2 s.
- Diffs pass `--no-ext-diff --no-color --no-textconv --src-prefix=a/ --dst-prefix=b/`, so user settings can't change what partial-commit patches are built from.
- The executable is `git` from `PATH` unless Settings name one (`git_set_executable`, applied on the worker by a `FIND_GIT` job).
- Git gets its own environment block with `GIT_TERMINAL_PROMPT=0` and `GIT_EDITOR=true`, so it never waits on a prompt or editor nobody can see; terminals and editors Surume opens keep the user's environment.
- Planned: redacting credentials from URLs in logs.

Repository validation uses `git rev-parse --show-toplevel`; the chosen folder must equal the returned top level after normalization. Users open repository roots only.

## Git Commands

Current:

- Status: `git status --porcelain=v2 -z --branch -u`: files (including unmerged), current branch, upstream and ahead/behind in one process launch
- Branches: `git branch --format=...`, `git branch -r --format=...`
- Log: `git log --format=...` with `%x1f` field separators
- Diff: `git diff`, `git diff --cached`, `git diff --no-index` for untracked files
- Branches: `git switch`, `git switch -c` (with `--track` for a remote branch), `git branch -d`
- Commit selection: `git reset -q` (index back to `HEAD`), `git add -A` with the ticked paths (`--pathspec-from-file`), then `git commit -m`
- Amend: `git commit --amend`; `git log -1 --format=%B` to load the message, `git branch -r --contains HEAD` to warn if it is pushed
- Discard: `git restore --source=HEAD --staged --worktree` for tracked paths, `git rm --cached` plus deleting from disk for new files
- Stash: `git stash push --include-untracked`, `git stash list`, `git stash show -p`, `git stash pop`, `git stash drop`
- History details: `git show -s --format=...`, `git show --name-status -z -M`, `git show <commit> -- <path>`
- Partial commits: `git apply --cached --recount` with a patch of the selected lines, after the ticked whole files are added
- Conflicts: `git rev-parse --absolute-git-dir` plus `MERGE_HEAD`, `rebase-merge`/`rebase-apply`, `CHERRY_PICK_HEAD`, `REVERT_HEAD` to find an operation in progress; `git add` to mark resolved; `git commit --no-edit` or `git -c core.editor=true <rebase|cherry-pick|revert> --continue`; `git <operation> --abort`
- Clone: `git clone -- <url> <folder>` (a cancellable network command)
- Sync: `git remote`, `git fetch <remote>`, `git pull` (`--no-rebase` unless `pull.rebase` is set), `git push <remote> HEAD:refs/heads/<upstream branch>`, `git push -u <remote> <branch>` to publish

## Partial Commits

For a partially ticked file, Surume builds a patch from that file's diff against `HEAD`, keeping only the selected changes:

- Selected `+` lines stay; unselected `+` lines are dropped.
- Selected `-` lines stay; unselected `-` lines become context lines.
- Hunks with nothing selected are left out; `git apply --recount` recounts the hunk headers.

The patch is applied to the freshly reset index with `git apply --cached`. The working tree is never touched. Only files changed in place can be split: new, deleted, renamed, binary and conflicted files stay whole-file. A selection is tied to the diff text it was made on and is dropped when that diff changes or `HEAD` moves.

## Rendering

- The file list, commit list, and diff draw only visible rows (`ImGuiListClipper`).
- Diffs are split into lines and classified once when loaded, not on every frame.
- Avoid allocations in the per-frame path: build labels into fixed buffers, not new strings.
- High-DPI aware, with a TTF font that covers non-ASCII file names.

## Error Handling

Errors show at the bottom of the right pane: the action that failed plus a plain-language explanation from `git_explain_error` (a table of known messages: authentication, unreachable remote, rejected push, conflicts, local changes in the way, missing identity, `index.lock`, ...), or Git's first line when the failure isn't a known one. Git's full output is behind a Details toggle; an x dismisses the message.

## Persistence

Two TOML files in `%APPDATA%\Surume`:

- `settings.toml`: `left_column_width`, `git_path`, `default_open_dir`, `auto_fetch_enabled`, `auto_fetch_interval_min`, `theme` (a theme key such as `matsuri`; unknown keys fall back to Matsuri).
- `repositories.toml`: `repos` (recent list) and `active` (last active repository).

Files are opened with wide-character APIs so non-ASCII user folders work, and settings save as soon as they change. `git_path` picks the git executable and `default_open_dir` the open dialog's starting folder.

## Build Layout

- `build.bat` builds a debug executable; `build.bat release` builds an optimized one; `build.bat profile` builds an optimized one with the measuring tools (`SURUME_TOOLS`: `--profile`, `--screenshot`, `--drive`).
- The executable goes to `bin/surume.exe` (tests: `bin/surume_tests.exe`); intermediate files go to `obj/`, which is emptied at the start of every build.
- Debug builds define `SURUME_DEBUG`, which enables `%APPDATA%\Surume\surume_debug.log` (overwritten on each launch).
- `src/surume.rc` embeds `src/surume.ico` (16 to 256 px) as icon resource 1: the exe icon and the window/taskbar icon. The logo source is `docs/logo/surume.svg`; `docs/logo/make_icon.py` regenerates `surume.png` and `surume.ico` from it (needs Pillow and Edge). Rejected concepts are kept in `docs/logo/concepts/`.

## Testing

`build.bat test` builds `bin\surume_tests.exe` from `src\tests\` plus the non-GUI modules (`git`, `persistence`, `log`) and runs it. It returns non-zero if any check fails.

- The tests create throwaway repositories under `%TEMP%\surume tests ë日\` (non-ASCII and spaces on purpose) and delete the folder afterwards.
- Covered (139 checks): the history graph's lanes, sync and clone (publish, push, fetch, pull, clone against a local bare repository, picking the remote, cancel), partial-commit patches, continuing and aborting a merge, error explanations, repository root validation, command-line quoting and UTF-8 round trips through commit messages, status parsing (renames, non-ASCII and quoted names, conflicts, ahead/behind), diffs of untracked files, branch and log parsing, branch create/switch/delete, commit selection, amend, discard, stash, commit details, and settings persistence (including theme) in a non-ASCII folder.
- Add a test with every new Git feature.
- `--profile <report.txt>` (debug and profile builds) waits for the repository and `--select` diff, times 240 frames' CPU work, and writes startup, frame times, memory checkpoints and every job's worker time.
- Debug builds take `--screenshot <file.bmp> [--theme <key>] [--select <changed file>]`: draw 90 frames, save the last one from the back buffer, and quit. It works while the PC is locked, when screen capture only sees a blank window.
- **UI scripts.** `powershell -File src\tests\ui\run.ps1 [-Names a,b]` (debug or profile build) plays every `src\tests\ui\*.txt` against the real GUI: each gets a fresh repository with a bare remote and its own settings folder (`--data`), and the report says which line failed, with a screenshot. `driver.cpp` (`--drive <script> --report <file>`) clicks, types and presses keys through Dear ImGui's input queue, so it works with the PC locked and never moves the real mouse. It finds items by label through Dear ImGui's test engine hooks (`IMGUI_ENABLE_TEST_ENGINE`, debug and profile builds only), and checks app state (`expect branch = main`) and Git (`expect_git log -1 --format=%s | = Subject`). Folder pickers take the script's answer, and Explorer and terminals are skipped. `net_*` scripts need the internet and run only when named. The command list is at the top of `driver.cpp`. Covered: the title row's hit tests and window buttons (`hittest`, `ncclick`), the history graph, every dialog (with screenshots), Open in Editor with a stand-in editor, commit, partial commit, ticking, amend, discard, stash, branches (create, switch, delete, switch with changes), push, fetch, pull, publish, a merge conflict continued and aborted, history, settings, clone, the repository picker, the filter and arrow keys, odd file names, an empty repository, detached `HEAD`, repeated clicks while busy, and window sizes and DPI changes. Add a script with every new UI flow.
- Manual QA against repositories with: a clean tree, untracked files, deleted and renamed files, merge conflicts, detached `HEAD`, no remote, ahead/behind state, and a very large change set.
