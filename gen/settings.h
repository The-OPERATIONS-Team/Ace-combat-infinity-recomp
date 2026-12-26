#ifndef ACI_SETTINGS_H
#define ACI_SETTINGS_H

typedef enum {
    SETTING_WINDOW,
    SETTING_PRESENT,
    SETTING_RENDER_SCALE,
    SETTING_FRAME_RATE,
    SETTING_ANISOTROPY,
    SETTING_SHOW_FPS,
    SETTING_LONG_MISSIONS,
    SETTING_OEL_DEBUG,
    SETTING_CAMPAIGN_CLEARED,
    SETTING_VR,
    SETTING_VR_VIEW,
    SETTING_VR_WORLD_SCALE,
    SETTING_VR_HUD_DISTANCE,
    SETTING_VR_HUD_SIZE,
    SETTING_COUNT
} Setting;

enum { WINDOW_WINDOWED, WINDOW_BORDERLESS };
enum { PRESENT_MAILBOX, PRESENT_FIFO, PRESENT_IMMEDIATE };
enum { VR_VIEW_IMMERSIVE, VR_VIEW_SCREEN };

int settings_get(Setting setting);
int settings_at_start(Setting setting);
void settings_set(Setting setting, int value);
int settings_save(void);

#endif
