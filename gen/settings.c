#include "settings.h"
#include "config.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { KIND_NAME, KIND_INTEGER, KIND_DECIMAL } Kind;

typedef struct {
    const char* section;
    const char* key;
    Kind kind;
    int low, high, initial;
    const char* names[4];
} Entry;

static const Entry table[SETTING_COUNT] = {
    [SETTING_WINDOW] = {"Video", "WindowMode", KIND_NAME, 0, 1, WINDOW_WINDOWED, {"windowed", "borderless"}},
    [SETTING_PRESENT] = {"Video", "Present", KIND_NAME, 0, 2, PRESENT_MAILBOX, {"mailbox", "fifo", "immediate"}},
    [SETTING_RENDER_SCALE] = {"Video", "RenderScale", KIND_DECIMAL, 500, 3000, 1000},
    [SETTING_FRAME_RATE] = {"Video", "FrameRateLimit", KIND_INTEGER, 30, 240, 30},
    [SETTING_ANISOTROPY] = {"Video", "AnisotropicFiltering", KIND_INTEGER, 1, 16, 1},
    [SETTING_SHOW_FPS] = {"Video", "ShowFps", KIND_INTEGER, 0, 1, 0},
    [SETTING_LONG_MISSIONS] = {"Game", "LongMissions", KIND_INTEGER, 0, 1, 0},
    [SETTING_OEL_DEBUG] = {"Game", "OelDebug", KIND_INTEGER, 0, 1, 1},
    [SETTING_CAMPAIGN_CLEARED] = {"Game", "CampaignCleared", KIND_INTEGER, 0, 1, 1},
    [SETTING_VR] = {"VR", "Enabled", KIND_INTEGER, 0, 1, 0},
    [SETTING_VR_VIEW] = {"VR", "View", KIND_NAME, 0, 1, VR_VIEW_IMMERSIVE, {"immersive", "screen"}},
    [SETTING_VR_WORLD_SCALE] = {"VR", "WorldScale", KIND_DECIMAL, 250, 4000, 1000},
    [SETTING_VR_HUD_DISTANCE] = {"VR", "HudDistance", KIND_DECIMAL, 1000, 50000, 10000},
    [SETTING_VR_HUD_SIZE] = {"VR", "HudSize", KIND_DECIMAL, 500, 2000, 1000},
};

static INIT_ONCE loaded = INIT_ONCE_STATIC_INIT;
static volatile LONG current[SETTING_COUNT];
static int started[SETTING_COUNT];
static int stored[SETTING_COUNT];

static int read_entry(const Entry* entry)
{
    const char* text = config_get(entry->section, entry->key);
    if (!text) return entry->initial;
    if (entry->kind == KIND_NAME) {
        for (int i = 0; i <= entry->high; i++)
            if (!_stricmp(text, entry->names[i])) return i;
    } else {
        char* end;
        double value = strtod(text, &end);
        double scale = entry->kind == KIND_DECIMAL ? 1000.0 : 1.0;
        int rounded = value > -1e6 && value < 1e6 ? (int)(value * scale + 0.5) : -1;
        if (end != text && !*end && rounded >= entry->low && rounded <= entry->high &&
            (entry->kind == KIND_DECIMAL || rounded == value)) return rounded;
    }
    fprintf(stderr, "[CONFIG] [%s] %s has an invalid value. Using the default.\n",
            entry->section, entry->key);
    return entry->initial;
}

static BOOL CALLBACK load_all(PINIT_ONCE once, PVOID parameter, PVOID* context)
{
    (void)once;
    (void)parameter;
    (void)context;
    for (int i = 0; i < SETTING_COUNT; i++) {
        started[i] = stored[i] = read_entry(&table[i]);
        current[i] = started[i];
    }
    return TRUE;
}

static void ensure_loaded(void)
{
    InitOnceExecuteOnce(&loaded, load_all, NULL, NULL);
}

int settings_get(Setting setting)
{
    ensure_loaded();
    return (int)InterlockedCompareExchange(&current[setting], 0, 0);
}

int settings_at_start(Setting setting)
{
    ensure_loaded();
    return started[setting];
}

void settings_set(Setting setting, int value)
{
    ensure_loaded();
    const Entry* entry = &table[setting];
    if (value < entry->low) value = entry->low;
    if (value > entry->high) value = entry->high;
    InterlockedExchange(&current[setting], value);
}

int settings_save(void)
{
    ensure_loaded();
    static char text[SETTING_COUNT][32];
    ConfigChange changes[SETTING_COUNT];
    int saved[SETTING_COUNT];
    size_t count = 0;
    for (int i = 0; i < SETTING_COUNT; i++) {
        const Entry* entry = &table[i];
        int value = saved[i] = settings_get((Setting)i);
        if (value == stored[i]) continue;
        if (entry->kind == KIND_NAME) snprintf(text[i], sizeof text[i], "%s", entry->names[value]);
        else if (entry->kind == KIND_INTEGER) snprintf(text[i], sizeof text[i], "%d", value);
        else {
            snprintf(text[i], sizeof text[i], "%d.%03d", value / 1000, value % 1000);
            size_t length = strlen(text[i]);
            while (text[i][length - 1] == '0' && text[i][length - 2] != '.') text[i][--length] = '\0';
        }
        changes[count++] = (ConfigChange){entry->section, entry->key, text[i]};
    }
    if (!count) return 1;
    if (!config_store(changes, count)) return 0;
    memcpy(stored, saved, sizeof stored);
    return 1;
}
