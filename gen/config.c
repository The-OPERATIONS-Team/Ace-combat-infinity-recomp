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

enum { MAX_CONFIG_SIZE = 1024 * 1024 };

static int config_path(wchar_t* path, size_t capacity, const wchar_t* file)
{
    DWORD length = GetModuleFileNameW(NULL, path, (DWORD)capacity);
    if (!length || length >= capacity) {
        fprintf(stderr, "[CONFIG] Could not locate the executable directory.\n");
        return 0;
    }
    wchar_t* name = wcsrchr(path, L'\\');
    if (!name || wcscpy_s(name + 1, capacity - (name + 1 - path), file)) {
        fprintf(stderr, "[CONFIG] Could not construct the config.ini path.\n");
        return 0;
    }
    return 1;
}

int config_load(void)
{
    wchar_t path[32768];
    if (!config_path(path, ARRAYSIZE(path), L"config.ini")) return 0;

    FILE* file = NULL;
    errno_t error = _wfopen_s(&file, path, L"rb");
    if (error == ENOENT) return 1;
    if (error) {
        fprintf(stderr, "[CONFIG] Could not open config.ini.\n");
        return 0;
    }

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

static const char* find_value(const char* section, const char* key)
{
    for (size_t i = entry_count; i > 0; i--) {
        const ConfigEntry* item = &entries[i - 1];
        if (!_stricmp(item->section, section) && !_stricmp(item->key, key))
            return item->value;
    }
    return NULL;
}

const char* config_get(const char* section, const char* key)
{
    const char* value = find_value(section, key);
    return value && *value ? value : NULL;
}

const char* config_tuning(const char* section, const char* key)
{
    /* A blank in the new section explicitly selects the built-in default. */
    const char* value = find_value(section, key);
    if (!value) value = find_value("Advanced", key);
    if (!value && !_stricmp(key, "SPU_EVENT_LOG"))
        value = find_value("Advanced", "SPUEVENTLOG");
    if (!value && !_stricmp(key, "SPU_THREAD_PRIORITY"))
        value = find_value("Advanced", "SPU_PRIO");
    return value && *value ? value : NULL;
}

const char* config_advanced(const char* key)
{
    /* The tuning call sites retain their original PS3_ option names. */
    return config_get("Advanced", key + (strncmp(key, "PS3_", 4) == 0 ? 4 : 0));
}

typedef struct {
    size_t start, end;
} Span;

static Span trim_span(const char* text, size_t start, size_t end)
{
    while (start < end && strchr(" \t\r", text[start])) start++;
    while (end > start && strchr(" \t\r", text[end - 1])) end--;
    return (Span){start, end};
}

static int span_is(const char* text, Span span, const char* word)
{
    size_t length = strlen(word);
    return span.end - span.start == length && !_strnicmp(text + span.start, word, length);
}

static int splice(char** text, size_t* size, Span span, const char* insert)
{
    size_t length = strlen(insert), removed = span.end - span.start;
    char* result = malloc(*size - removed + length + 1);
    if (!result) return 0;
    memcpy(result, *text, span.start);
    memcpy(result + span.start, insert, length);
    memcpy(result + span.start + length, *text + span.end, *size - span.end);
    *size = *size - removed + length;
    result[*size] = '\0';
    free(*text);
    *text = result;
    return 1;
}

static int apply_change(char** text, size_t* size, const ConfigChange* change, const char* newline)
{
    int in_section = 0, section_found = 0, value_found = 0;
    size_t position = *size >= 3 && !memcmp(*text, "\xef\xbb\xbf", 3) ? 3 : 0;
    size_t insert_at = 0;
    Span value = {0, 0};
    while (position < *size) {
        const char* next = memchr(*text + position, '\n', *size - position);
        size_t end = next ? (size_t)(next - *text) : *size;
        Span line = trim_span(*text, position, end);
        size_t after = next ? end + 1 : end;
        if (line.start < line.end) {
            char first = (*text)[line.start];
            if (first == '[') {
                Span name = trim_span(*text, line.start + 1, line.end - 1);
                in_section = span_is(*text, name, change->section);
                if (in_section) section_found = 1;
            } else if (in_section && first != ';' && first != '#') {
                const char* equals = memchr(*text + line.start, '=', line.end - line.start);
                if (equals) {
                    size_t split = (size_t)(equals - *text);
                    if (span_is(*text, trim_span(*text, line.start, split), change->key)) {
                        value = trim_span(*text, split + 1, line.end);
                        value_found = 1;
                    }
                }
            }
            if (in_section) insert_at = after;
        }
        position = after;
    }

    char line[256];
    if (value_found) {
        int spaced = value.start == value.end && (*text)[value.start - 1] == '=';
        snprintf(line, sizeof line, "%s%s", spaced ? " " : "", change->value);
        return splice(text, size, value, line);
    }
    if (!section_found) insert_at = *size;
    int open_line = insert_at && (*text)[insert_at - 1] != '\n';
    if (section_found)
        snprintf(line, sizeof line, "%s%s = %s%s", open_line ? newline : "", change->key,
                 change->value, newline);
    else
        snprintf(line, sizeof line, "%s%s[%s]%s%s = %s%s", open_line ? newline : "",
                 insert_at ? newline : "", change->section, newline, change->key, change->value, newline);
    return splice(text, size, (Span){insert_at, insert_at}, line);
}

static int write_file(const wchar_t* path, const char* text, size_t size)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD written = 0;
    int ok = WriteFile(file, text, (DWORD)size, &written, NULL) && written == size && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

int config_store(const ConfigChange* changes, size_t count)
{
    wchar_t path[32768], temporary[32768];
    if (!config_path(path, ARRAYSIZE(path), L"config.ini") ||
        !config_path(temporary, ARRAYSIZE(temporary), L"config.ini.tmp")) return 0;

    char* text = NULL;
    size_t size = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER length;
        DWORD got = 0;
        int ok = GetFileSizeEx(file, &length) && length.QuadPart <= MAX_CONFIG_SIZE &&
                 (text = malloc((size_t)length.QuadPart + 1)) &&
                 ReadFile(file, text, (DWORD)length.QuadPart, &got, NULL) && got == length.QuadPart;
        CloseHandle(file);
        if (!ok) {
            free(text);
            fprintf(stderr, "[CONFIG] Could not read config.ini to save settings.\n");
            return 0;
        }
        size = got;
        text[size] = '\0';
    } else if (GetLastError() == ERROR_FILE_NOT_FOUND) {
        text = calloc(1, 1);
        if (!text) return 0;
    } else {
        fprintf(stderr, "[CONFIG] Could not open config.ini to save settings.\n");
        return 0;
    }

    const char* newline = !size || strstr(text, "\r\n") ? "\r\n" : "\n";
    int ok = 1;
    for (size_t i = 0; i < count && ok; i++) ok = apply_change(&text, &size, &changes[i], newline);
    ok = ok && write_file(temporary, text, size) &&
         MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        DeleteFileW(temporary);
        fprintf(stderr, "[CONFIG] Could not save settings to config.ini.\n");
    }
    SecureZeroMemory(text, size);
    free(text);
    return ok;
}
