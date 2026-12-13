# Tasks

Surume is the Gitaluna codebase moved into its own repo and redesigned (see `DESIGN.md` and `ARCHITECTURE.md`). The first version ships as one release when every task under **Features: v1** is done, plus the bugs.

Each task has a permanent ID: a group letter and a number, like `G3`. New tasks take the next number in their group. IDs are never reused or renumbered when tasks move or finish.

| Letter | Group | Next |
| --- | --- | --- |
| `N` | Next / big-ticket work | N3 |
| `G` | Git bugs | G7 |
| `U` | GUI bugs | U9 |
| `A` | App bugs | A5 |
| `F` | Features | F27 |
| `I` | Improvements | I9 |
| `C` | Chores (repo, build, structure) | C9 |

## Next

Status (2026-12-13): every Features: v1 task, bug and improvement is done, and of Features: later so are F19, F20, F21, F25 and F26. The UI scripts (C8) drive every flow through the real GUI; what's left before the release is pushing to a remote that asks for credentials (see below). Still open: F22 host integration (needs a decision, see the task), F23 syntax highlighting.

Working notes:

- `build.bat test` runs 139 checks against throwaway repos (sync uses a local bare repository as the remote). Add a test with each Git feature.
- `powershell -File src\tests\ui\run.ps1` plays the UI scripts (23 flows) against the real GUI, even with the PC locked; `-Names net_clone` also clones and fetches from GitHub over HTTPS. Add a script with each UI flow.
- Not covered by the scripts: pushing to a remote that asks for credentials (and Cancel during a slow push), the mouse drag itself (the title row's hit tests are covered), and Explorer and terminal launch (skipped in scripted runs).
- `bin\surume.exe --screenshot out.bmp --theme washi` (debug build) saves what the app draws, even with the PC locked. `build.bat profile` then `--profile report.txt [--select file]` measures it; timings taken while the PC is locked are only trustworthy for the worker-side job lines.
- Python edits to C++ containing backslashes break when passed through a bash heredoc. Write the script to a file first.

## Bugs

### Git (`git.cpp`)

- [x] G1 **8.3 short paths and `subst` drives are rejected.** `git_get_repo_root` compares the chosen path to Git's long-form top-level path as text, so a path like `C:\Users\ROYALP~1\repo` fails. The folder picker returns long paths, so this only affects paths typed or restored from elsewhere. Normalize with `GetLongPathNameW` or `GetFinalPathNameByHandleW` first.
- [x] G2 **Diffs show only the staged part** of a file that has both staged and unstaged changes.
- [x] G3 **Commit failure shows an empty reason.** With nothing staged, Git writes "nothing to commit" to stdout, not stderr.
- [x] G4 **Conflicts look like modifications.** Unmerged files (`UU`, `AA`, ...) get the yellow `M` badge. v1 minimum: a distinct conflicted badge and a message saying the merge must be finished in an editor or terminal.
- [x] G5 **`checkout <name>` is ambiguous** if a branch and a file share a name. Use `git switch`.

### GUI (`gui.cpp`)

- [x] U1 **View > Changes / History does nothing.** It sets `state.nav_mode`, but the tab bar never reads it.
- [x] U2 **File > Exit does nothing.**
- [x] U3 **Commit button is enabled when nothing is staged.**
- [x] U4 **Missing Git isn't handled.** `is_git_found` is never checked by the GUI: no error is shown and repo actions stay enabled.
- [x] U5 **Large diffs are slow.** `render_diff` draws every line every frame; use `ImGuiListClipper`.
- [x] U6 **Commit text carries across repo switches**, and the 1024-byte description buffer truncates silently.
- [x] U7 **Long relative dates** ("2 years, 3 months ago") overlap the hash in History.

### App (`main.cpp`, `persistence.cpp`)

- [x] A1 **Settings aren't saved for non-ASCII Windows usernames.** `fopen_s` and `toml_parse_file_ex` take ANSI paths. Use wide-char file APIs.
- [x] A2 **Likely spins the CPU while minimized.** `Present(1, 0)` returns immediately when occluded; check for `DXGI_STATUS_OCCLUDED` and sleep, like the ImGui example does.
- [x] A3 **`window_shutdown` destroys an already-destroyed window** (harmless, but wrong).
- [x] A4 **`imgui.ini` is written to the working directory.** The app owns its layout, so set `io.IniFilename = nullptr` and drop the `.gitignore` entry.

## Features: v1

- [x] F1 **Checkbox commit selection.** A checkbox per file plus tick-all; new changes ticked by default; ticks kept per path across refreshes; already-staged files load ticked. Commit resets the index, stages the ticked files, then commits. See DESIGN.md, Review and Commit Changes.
- [x] F2 **Sync button.** Fetch, pull, push or publish, picked from the branch state (pull first when ahead and behind); Cancel while it runs. Network commands run in a job object with no timeout, so cancelling ends credential helpers too; `GIT_TERMINAL_PROMPT=0`. Also in the Repository menu. With several remotes and no origin, publish asks which remote.
- [x] F3 Ahead/behind counts. Switch status to `git status --porcelain=v2 -z --branch` to get status, upstream and ahead/behind in one process launch.
- [x] F4 Auto-fetch on the configured interval; the main loop's wait wakes for it, and failures stay in the log.
- [x] F5 Repo refresh when the window regains focus, and on F5. The file list is stale until the app runs a Git action.
- [x] F6 History: commit details and changed files.
- [x] F7 Changed-file path filter.
- [x] F8 Branch state markers (local / remote / tracking all render the same).
- [x] F9 Remove a repository from the recent list (x button or right-click); repositories whose folder is gone or no longer a repository are marked unavailable.
- [x] F10 Binary and large-file diff placeholders.
- [x] F11 Settings that take effect: the Git executable path (re-checked when changed), the open dialog's starting folder.
- [x] F12 **Background jobs.** One Win32 worker thread with a job queue, per ARCHITECTURE.md: plain-data jobs and results, stale results dropped by generation, coalesced refreshes, exclusive mutations. (Cancellable network jobs without a fixed timeout moved to F2; there are no network jobs yet.) Includes splitting `AppState` by writer (snapshot, selection, view, requests, settings) and moving the GUI's direct Git calls into jobs (absorbs I6).
- [x] F13 Keyboard shortcuts and context menus: F5, Ctrl+1/2, Up/Down, Ctrl+Enter commit, Ctrl+O open, Ctrl+Shift+N new branch, Ctrl+Shift+T fetch, Ctrl+Shift+P pull, Ctrl+P push, hints in the menus; right-click menus on files, branches (switch, delete, copy name) and commits (copy SHA, subject).
- [x] F14 Tests: Git output parsing against a throwaway repo.
- [x] F15 **Partial commits.** Line and hunk checkboxes in the diff gutter for files changed in place; the file checkbox shows a mixed state. Commit builds a patch from the selected lines and applies it with `git apply --cached --recount`. New, deleted, renamed, binary and conflicted files stay whole-file.
- [x] F16 **Discard changes.** Context menu on a file or selection, and "Discard all changes..." in the Repository menu. Confirms first; untracked files are deleted.
- [x] F17 **Stash.** "Stash all changes" (including untracked) in the Branch menu; a "Stashed changes" row in the Changes list with Restore and Discard; offer to stash when switching branches with changes.
- [x] F18 **Amend last commit.** Checkbox in the commit footer that loads the last message and commits with `--amend`; warns when the commit is already pushed.

## Features: later

- [x] F19 Conflict handling: a banner while a merge, rebase, cherry-pick or revert is in progress, with Continue (once nothing is conflicted) and Abort; Mark as resolved on conflicted files. Plain commits are blocked during the operation (committing resets the index).
- [x] F20 Clone by URL: File > Clone Repository (Ctrl+Shift+O), cancellable, opens the clone.
- [x] F21 Branch graph in History: lanes laid out on the worker (`graph.cpp`) from `git log --topo-order` parents, drawn beside each commit row with the theme's accent and Git colours; merges are rings. Unit tests for the layout and a UI script with screenshots.
- [ ] F22 GitHub (or other host) integration: sign-in, browse repositories, pull requests. Note: DESIGN.md's Product Goals say no accounts or host-specific APIs; decide before building.
- [ ] F23 Syntax highlighting, side-by-side and word-level diffs.
- [x] F25 External editor setting (Open in Editor, Ctrl+Shift+A; a file's right-click menu) and confirmation preferences for discarding changes and stashes.
- [x] F26 Plain-language error messages for known Git failures, Git's output behind Details, dismissable.

## Improvements

- [x] I1 High-DPI support (`ImGui_ImplWin32_EnableDpiAwareness` or a manifest); the window is blurry on scaled displays.
- [x] I2 Load a TTF font with wider glyph coverage so non-ASCII file names don't render as `?`.
- [x] I3 Add `/utf-8` to `build.bat`; `gui.cpp` contains UTF-8 characters.
- [x] I4 Only redraw when something changes instead of rendering at 60 fps while idle.
- [x] I5 Save settings when they change, not only on a clean exit.
- [x] I6 Stop the GUI calling Git directly; route actions through request flags handled in `main.cpp`, like Open Repository. Part of F12.
- [x] I7 Clean up `.gitignore`: drop the leftover CMake, Visual Studio project, compiler output and `*.log` entries.
- [x] I8 Add a `compile_flags.txt` so clangd in VS Code finds the ImGui and tomlc17 headers.

## Done

- [x] N1 **Redesign the app.** Performance as the product identity with measurable targets; GitHub Desktop layout with checkbox commit selection (staged at commit time); v1 adds partial commits, discard, stash, amend and History details; no clone or GitHub integration; one Win32 worker thread for Git jobs; ships as one release. See `DESIGN.md` and `ARCHITECTURE.md`.
- [x] N2 **Make a logo.** Flat orange kraken mascot (`docs/logo/surume.svg`), built into `src/surume.ico` (16 to 256 px) and embedded in the exe via `src/surume.rc`; also the window and taskbar icon. The minimal-mark and pixel-art concepts are kept in `docs/logo/concepts/`.
- [x] C1 **Rename Gitaluna to Surume** everywhere: `src/` (window title, log names, platform code) and the docs.
- [x] C2 **Remove CMake.** Replaced with a plain `build.bat`; exe to `bin/`, intermediates to `obj/`.
- [x] C3 **Tidy the layout.** Docs in `docs/`, lowercase snake_case source files, `.hpp` headers, debug log in `%APPDATA%\Surume`.
- [x] C4 **Merge modules.** `app` and `platform_win32` folded into `main.cpp`; `ui` renamed to `gui`.
- [x] C5 **Convert `src/` to `dev-standards/cpp/cpp.md`.** snake_case with module prefixes, no namespaces, Allman braces, named constants, no lambdas, iostreams or member functions, `bool` plus out-parameter error handling, `/W4 /WX`.
- [x] F24 **Themes** per `dev-standards/themes/themes.md`, ported from Hanko: Matsuri by default (textbook font, shippo pattern behind the diff area, lantern colours for Git states), Graphite, Daylight and Washi, picked in Settings and saved by key. Custom title row like Hanko: the kraken icon, the menus, スルメ in the middle (Matsuri), and drawn window buttons that Windows treats as its own (snap layouts work). Monospace (Consolas) for code and written text: diffs, commit message boxes, commit messages and hashes; the theme's font for the rest of the UI. Fonts are read once and shared (Yu Gothic for CJK instead of Microsoft YaHei loaded twice). Debug builds gained `--screenshot`, `--theme` and `--select`.
- [x] C7 **Stress test and bug sweep.** Stress repositories (10,000 changed files, a 150,000-line diff, 20,000 commits and 2,000 branches) and `build.bat profile` with `--profile`. Fixed: git output read 4 KB per 10 ms (a 10 MB diff took 26 s, now 0.2 s; 10,000 files 2.5 s, now 0.2 s), whole-diff scans every frame, fonts copied into memory (now mapped), the blit swap chain (now flip model). Three independent code reviews; fixed about 25 bugs, among them a partial commit gluing two lines, diff settings redirecting patches, commits allowed with conflict markers, right-click menus acting on the wrong file after a refresh, mutations killed at 15 s, a CPU spin while minimized, settings files truncated on a failed write, remote names with '/', a lost cancel hanging the exit, and stale line picks. Regression tests for the Git-layer ones (125 checks).
- [x] C8 **UI scripts.** `driver.cpp` (`--drive`) plays scripts of clicks, keys and checks against the real GUI through Dear ImGui's input queue and test engine hooks; `src\tests\ui\run.ps1` runs 22 flows on fresh repositories, including the title row's hit tests and window buttons, every dialog, and Open in Editor (with a stand-in editor). Found and fixed: the New Branch name box didn't take focus (typing did nothing until clicked), Escape didn't close most dialogs, menus, pickers or combos, the left column's padding was ignored (child windows without a border drop it), file names sat below their row highlight, labels and hints cut off or overlapping in Settings, Clone, Delete Branch and Switch Branch, "Stash them" for one change, and the discard menu items kept "..." with the confirmation turned off.
- [x] C6 **Standards audit.** No AI attribution (`CLAUDE.md`, `.claude/settings.json`, history rewritten), build artifacts out of git and history, third-party headers as `/external:I`, documented the no-`build.sh` and open-log-file exceptions.
- [x] G6 **Fix `git.cpp` command and parsing bugs** (with the conversion): `CreateProcessW` with UTF-8 to UTF-16 conversion, Windows command-line quoting rules (backslashes, quotes, empty arguments), `git status --porcelain -z` (renames as new/old, no quoted paths), and `-c core.quotepath=false` on every command. Verified against a throwaway repo with a non-ASCII path, a non-ASCII file name with spaces and quotes, a rename, and a commit message with backslashes, quotes and emoji.
- [x] U8 **Fix branch picker iterating a list it replaces.** Checking out a branch refreshed `state.branches` while the picker was looping over it.
