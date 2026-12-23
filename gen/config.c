#include "config.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <io.h>
#include <share.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char* section;
    const char* key;
    const char* value;
} ConfigEntry;

static ConfigEntry* entries;
static size_t entry_count;

static char* trim(char* text)
{
    const char* whitespace = " \t\r";
    text += strspn(text, whitespace);
    size_t end = strlen(text);
    while (end && strchr(whitespace, text[end - 1])) end--;
    text[end] = '\0';
    return text;
}

static int parse_config(char* data)
{
    const char* section = "";
    size_t capacity = 0;
    char* line = data;
    for (unsigned number = 1; line; number++) {
        char* next = strchr(line, '\n');
        if (next) *next++ = '\0';
        line = trim(line);
        if (*line == '[') {
            char* end = strchr(line + 1, ']');
            if (!end || end[1]) goto invalid;
            *end = '\0';
            section = trim(line + 1);
            if (!*section) goto invalid;
        } else if (*line && *line != ';' && *line != '#') {
            char* value = strchr(line, '=');
            if (!value || !*section) goto invalid;
            *value++ = '\0';
            char* key = trim(line);
            if (!*key) goto invalid;
            value = trim(value);
            size_t length = strlen(value);
            if (length >= 2 && *value == '"' && value[length - 1] == '"') {
                value[length - 1] = '\0';
                value++;
            }
            if (entry_count == capacity) {
                size_t new_capacity = capacity ? capacity * 2 : 32;
                ConfigEntry* resized = realloc(entries, new_capacity * sizeof(*entries));
                if (!resized) {
                    fprintf(stderr, "[CONFIG] Could not allocate memory for config.ini.\n");
                    return 0;
                }
                entries = resized;
                capacity = new_capacity;
            }
            entries[entry_count++] = (ConfigEntry){section, key, value};
        }
        line = next;
        continue;

    invalid:
        fprintf(stderr, "[CONFIG] Invalid INI syntax at line %u.\n", number);
        return 0;
    }
    return 1;
}

void config_enter_folder(void)
{
    wchar_t path[32768];
    DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    wchar_t* name = length && length < ARRAYSIZE(path) ? wcsrchr(path, L'\\') : NULL;
    if (!name) return;
    name[1] = L'\0';
    if (!SetCurrentDirectoryW(path)) return;
    CreateDirectoryW(L"logs", NULL);
    CreateDirectoryW(L"out", NULL);

    HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode;
    if (output && output != INVALID_HANDLE_VALUE && !GetConsoleMode(output, &mode)) return;
    FILE* log = _wfsopen(L"logs\\run.txt", L"w", _SH_DENYWR);
    if (!log) return;
    if (_fileno(stderr) >= 0 || freopen("NUL", "w", stderr)) {
        fflush(stderr);
        _dup2(_fileno(log), _fileno(stderr));
    }
    fclose(log);
}

int config_load(void)
{
    wchar_t path[32768];
    DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) {
        fprintf(stderr, "[CONFIG] Could not locate the executable directory.\n");
        return 0;
    }
    wchar_t* name = wcsrchr(path, L'\\');
    if (!name || wcscpy_s(name + 1, ARRAYSIZE(path) - (name + 1 - path), L"config.ini")) {
        fprintf(stderr, "[CONFIG] Could not construct the config.ini path.\n");
        return 0;
    }

    FILE* file = NULL;
    errno_t error = _wfopen_s(&file, path, L"rb");
    if (error == ENOENT) return 1;
    if (error) {
        fprintf(stderr, "[CONFIG] Could not open config.ini.\n");
        return 0;
    }

    enum { MAX_CONFIG_SIZE = 1024 * 1024 };
    long size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    char* data = size >= 0 && size <= MAX_CONFIG_SIZE ? malloc((size_t)size + 1) : NULL;
    int ok = data && !fseek(file, 0, SEEK_SET) && fread(data, 1, size, file) == (size_t)size &&
             !memchr(data, '\0', size);
    fclose(file);
    if (!ok) {
        free(data);
        fprintf(stderr, "[CONFIG] Could not read config.ini as a text file.\n");
        return 0;
    }
    data[size] = '\0';
    char* start = size >= 3 && !memcmp(data, "\xef\xbb\xbf", 3) ? data + 3 : data;
    if (!parse_config(start)) {
        free(entries);
        entries = NULL;
        entry_count = 0;
        free(data);
        return 0;
    }
    /* Keep the parsed text alive for settings cached by the runtime. */
    return 1;
}

const char* config_get(const char* section, const char* key)
{
    for (size_t i = entry_count; i > 0; i--) {
        const ConfigEntry* item = &entries[i - 1];
        if (!_stricmp(item->section, section) && !_stricmp(item->key, key))
            return *item->value ? item->value : NULL;
    }
    return NULL;
}

const char* config_advanced(const char* key)
{
    /* The tuning call sites retain their original PS3_ option names. */
    return config_get("Advanced", key + (strncmp(key, "PS3_", 4) == 0 ? 4 : 0));
}
