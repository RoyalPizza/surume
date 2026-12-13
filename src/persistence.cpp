#include "persistence.hpp"

#include "log.hpp"
#include "tomlc17.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

constexpr int WIDE_PATH_SIZE = MAX_PATH * 2;
constexpr size_t READ_CHUNK_SIZE = 4096;
constexpr const char* UTF8_BOM = "\xEF\xBB\xBF";
constexpr size_t UTF8_BOM_SIZE = 3;

// Open a file by UTF-8 path. The narrow CRT functions use the ANSI code page, which breaks
// on user folders with non-ASCII names. Returns nullptr on failure.
static FILE* open_file(const std::string& path, const wchar_t* mode)
{
    wchar_t wide_path[WIDE_PATH_SIZE] = {};
    if (MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide_path, WIDE_PATH_SIZE) == 0)
    {
        return nullptr;
    }

    FILE* file = nullptr;
    if (_wfopen_s(&file, wide_path, mode) != 0)
    {
        return nullptr;
    }
    return file;
}

// Parse a TOML file. A UTF-8 byte order mark (Notepad, PowerShell 5) is skipped; otherwise it
// becomes part of the first key's name. Returns false if the file is missing or invalid;
// toml must still be freed.
static bool parse_toml_file(const std::string& path, toml_result_t& toml)
{
    toml = {};
    FILE* file = open_file(path, L"rb");
    if (file == nullptr)
    {
        return false;
    }

    std::string text;
    char chunk[READ_CHUNK_SIZE];
    size_t read_count = 0;
    while ((read_count = fread(chunk, 1, sizeof(chunk), file)) > 0)
    {
        text.append(chunk, read_count);
    }
    fclose(file);

    size_t start = text.compare(0, UTF8_BOM_SIZE, UTF8_BOM) == 0 ? UTF8_BOM_SIZE : 0;
    toml = toml_parse(text.c_str() + start, (int)(text.size() - start));
    return toml.ok;
}

static std::string escape_toml(const std::string& text)
{
    std::string escaped;
    for (char c : text)
    {
        if (c == '\\')
        {
            escaped += "\\\\";
        }
        else if (c == '"')
        {
            escaped += "\\\"";
        }
        else
        {
            escaped += c;
        }
    }
    return escaped;
}

static void load_repositories(AppState& state, const std::string& path)
{
    toml_result_t toml;
    if (!parse_toml_file(path, toml))
    {
        LOG_DEBUG("persistence: repositories.toml not found or invalid (first run?)");
        toml_free(toml);
        return;
    }

    toml_datum_t active = toml_get(toml.toptab, "active");
    if (active.type == TOML_STRING)
    {
        state.restore_repo = active.u.s;
        LOG_INFO("persistence: restore_repo='%s'", state.restore_repo.c_str());
    }

    toml_datum_t repos = toml_get(toml.toptab, "repos");
    if (repos.type == TOML_ARRAY)
    {
        for (int i = 0; i < repos.u.arr.size; ++i)
        {
            if (repos.u.arr.elem[i].type == TOML_STRING)
            {
                state.recent_repos.push_back(repos.u.arr.elem[i].u.s);
            }
        }
        LOG_INFO("persistence: loaded %d recent repos", (int)state.recent_repos.size());
    }

    toml_free(toml);
}

static void load_settings(AppState& state, const std::string& path)
{
    toml_result_t toml;
    if (!parse_toml_file(path, toml))
    {
        LOG_DEBUG("persistence: settings.toml not found or invalid (first run?)");
        toml_free(toml);
        return;
    }

    // Accept integers too: a hand-edited "280" is a TOML integer, not a float
    toml_datum_t width = toml_get(toml.toptab, "left_column_width");
    if (width.type == TOML_FP64)
    {
        state.left_column_width = (float)width.u.fp64;
    }
    else if (width.type == TOML_INT64)
    {
        state.left_column_width = (float)width.u.int64;
    }

    toml_datum_t git_path = toml_get(toml.toptab, "git_path");
    if (git_path.type == TOML_STRING)
    {
        state.settings.git_path = git_path.u.s;
    }

    toml_datum_t open_directory = toml_get(toml.toptab, "default_open_dir");
    if (open_directory.type == TOML_STRING)
    {
        state.settings.default_open_directory = open_directory.u.s;
    }

    toml_datum_t auto_fetch = toml_get(toml.toptab, "auto_fetch_enabled");
    if (auto_fetch.type == TOML_BOOLEAN)
    {
        state.settings.is_auto_fetch_enabled = auto_fetch.u.boolean;
    }

    toml_datum_t interval = toml_get(toml.toptab, "auto_fetch_interval_min");
    if (interval.type == TOML_INT64)
    {
        state.settings.auto_fetch_interval_minutes = (int)interval.u.int64;
    }

    toml_datum_t editor = toml_get(toml.toptab, "editor_path");
    if (editor.type == TOML_STRING)
    {
        state.settings.editor_path = editor.u.s;
    }

    toml_datum_t confirm_discard = toml_get(toml.toptab, "confirm_discard");
    if (confirm_discard.type == TOML_BOOLEAN)
    {
        state.settings.is_discard_confirmed = confirm_discard.u.boolean;
    }

    toml_datum_t confirm_drop = toml_get(toml.toptab, "confirm_drop_stash");
    if (confirm_drop.type == TOML_BOOLEAN)
    {
        state.settings.is_stash_drop_confirmed = confirm_drop.u.boolean;
    }

    toml_datum_t theme = toml_get(toml.toptab, "theme");
    if (theme.type == TOML_STRING)
    {
        state.settings.theme = theme.u.s;
    }

    LOG_INFO("persistence: settings loaded");
    toml_free(toml);
}

static bool save_repositories(const AppState& state, const std::string& path)
{
    FILE* file = open_file(path, L"w");
    if (file == nullptr)
    {
        LOG_ERROR("persistence: failed to open repositories.toml for writing");
        return false;
    }

    // Until the remembered repository reopens, keep remembering it
    const std::string& active = state.active_repo.empty() ? state.restore_repo : state.active_repo;
    fprintf(file, "active = \"%s\"\n", escape_toml(active).c_str());
    fprintf(file, "repos  = [\n");
    for (const std::string& repo : state.recent_repos)
    {
        fprintf(file, "  \"%s\",\n", escape_toml(repo).c_str());
    }
    fprintf(file, "]\n");
    fclose(file);
    return true;
}

static bool save_settings(const AppState& state, const std::string& path)
{
    FILE* file = open_file(path, L"w");
    if (file == nullptr)
    {
        LOG_ERROR("persistence: failed to open settings.toml for writing");
        return false;
    }

    const AppSettings& settings = state.settings;
    fprintf(file, "left_column_width       = %.1f\n", state.left_column_width);
    fprintf(file, "git_path                = \"%s\"\n", escape_toml(settings.git_path).c_str());
    fprintf(file, "default_open_dir        = \"%s\"\n",
        escape_toml(settings.default_open_directory).c_str());
    fprintf(file, "auto_fetch_enabled      = %s\n",
        settings.is_auto_fetch_enabled ? "true" : "false");
    fprintf(file, "auto_fetch_interval_min = %d\n", settings.auto_fetch_interval_minutes);
    fprintf(file, "theme                   = \"%s\"\n", escape_toml(settings.theme).c_str());
    fprintf(file, "editor_path             = \"%s\"\n", escape_toml(settings.editor_path).c_str());
    fprintf(file, "confirm_discard         = %s\n",
        settings.is_discard_confirmed ? "true" : "false");
    fprintf(file, "confirm_drop_stash      = %s\n",
        settings.is_stash_drop_confirmed ? "true" : "false");
    fclose(file);
    return true;
}

void persistence_load(AppState& state, const std::string& directory)
{
    if (directory.empty())
    {
        LOG_WARN("persistence_load: no app data directory");
        return;
    }

    LOG_INFO("persistence_load from '%s'", directory.c_str());
    load_repositories(state, directory + "repositories.toml");
    load_settings(state, directory + "settings.toml");
}

bool persistence_save(const AppState& state, const std::string& directory)
{
    if (directory.empty())
    {
        LOG_WARN("persistence_save: no app data directory");
        return false;
    }

    LOG_INFO("persistence_save to '%s'", directory.c_str());
    bool is_repositories_saved = save_repositories(state, directory + "repositories.toml");
    bool is_settings_saved = save_settings(state, directory + "settings.toml");
    return is_repositories_saved && is_settings_saved;
}
