#include "menu.h"
#include "settings.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int value;
    const char* name;
} Choice;

typedef struct {
    const char* label;
    int setting;
    const Choice* choices;
    int count;
    const char* help;
} Row;

typedef struct {
    const char* name;
    const Row* rows;
    int count;
} Page;

#define LIST(list) list, (int)(sizeof list / sizeof *list)
enum { RECENTER = -1 };

static const Choice off_on[] = {{0, "Off"}, {1, "On"}};
static const Choice window_modes[] = {{WINDOW_WINDOWED, "Window"}, {WINDOW_BORDERLESS, "Full Screen"}};
static const Choice sync_modes[] = {{PRESENT_FIFO, "On"}, {PRESENT_MAILBOX, "Off"}, {PRESENT_IMMEDIATE, "Off (Tearing)"}};
static const Choice scales[] = {
    {500, "640 x 360"}, {750, "960 x 540"}, {1000, "1280 x 720"}, {1250, "1600 x 900"}, {1500, "1920 x 1080"},
    {1750, "2240 x 1260"}, {2000, "2560 x 1440"}, {2250, "2880 x 1620"}, {2500, "3200 x 1800"},
    {2750, "3520 x 1980"}, {3000, "3840 x 2160"}};
static const Choice rates[] = {
    {30, "30"}, {40, "40"}, {45, "45"}, {50, "50"}, {60, "60"}, {72, "72"}, {75, "75"}, {80, "80"},
    {90, "90"}, {100, "100"}, {120, "120"}, {144, "144"}, {165, "165"}, {180, "180"}, {240, "240"}};
static const Choice filters[] = {{1, "Off"}, {2, "2x"}, {4, "4x"}, {8, "8x"}, {16, "16x"}};
static const Choice views[] = {{VR_VIEW_IMMERSIVE, "Immersive"}, {VR_VIEW_SCREEN, "Screen"}};
static const Choice world_scales[] = {
    {250, "25%"}, {500, "50%"}, {750, "75%"}, {1000, "100%"}, {1500, "150%"}, {2000, "200%"}, {4000, "400%"}};
static const Choice distances[] = {
    {1500, "1.5 m"}, {2500, "2.5 m"}, {5000, "5 m"}, {10000, "10 m"}, {20000, "20 m"}, {50000, "50 m"}};
static const Choice sizes[] = {
    {500, "50%"}, {600, "60%"}, {700, "70%"}, {800, "80%"}, {900, "90%"}, {1000, "100%"}, {1250, "125%"}, {1500, "150%"}, {1750, "175%"},
    {2000, "200%"}};

static const Row graphics_rows[] = {
    {"Display", SETTING_WINDOW, LIST(window_modes), "Choose between a window and the full screen."},
    {"Vertical Sync", SETTING_PRESENT, LIST(sync_modes), "Wait for the monitor before showing each frame.\nTurn this off to lower input delay."},
    {"Resolution", SETTING_RENDER_SCALE, LIST(scales), "Set the resolution the game is rendered at.\nBelow 1280 x 720, only the 3D scene is reduced."},
    {"Frame Rate Limit", SETTING_FRAME_RATE, LIST(rates), "Set the highest frame rate the game may reach.\nThe original game runs at 30."},
    {"Anisotropic Filtering", SETTING_ANISOTROPY, LIST(filters), "Keep the ground sharp when seen from a low angle."},
    {"Show Frame Rate", SETTING_SHOW_FPS, LIST(off_on), "Display the frame rate in the upper right corner."},
};
static const Row vr_rows[] = {
    {"VR Mode", SETTING_VR, LIST(off_on), "Play with a VR headset.\nConnect the headset before starting the game."},
    {"View", SETTING_VR_VIEW, LIST(views), "Immersive: look around freely from inside the scene.\nScreen: play on a large 3D screen in front of you."},
    {"World Scale", SETTING_VR_WORLD_SCALE, LIST(world_scales), "Set how large the world looks.\nLower values make it look smaller and strengthen the 3D effect."},
    {"HUD Distance", SETTING_VR_HUD_DISTANCE, LIST(distances), "Set how far away the HUD, menus and screen appear."},
    {"HUD Size", SETTING_VR_HUD_SIZE, LIST(sizes), "Set the size of the HUD, menus and screen.\nTarget markers stay on their targets at every size."},
    {"Recenter View", RECENTER, NULL, 0, "Face forward and confirm to reset the view."},
};
static const Row game_rows[] = {
    {"30-Minute Missions", SETTING_LONG_MISSIONS, LIST(off_on),
     "Applies when the next mission timer starts.\nUse the same setting as other players."},
};
static const Page pages[] = {
    {"Graphics", LIST(graphics_rows)}, {"VR", LIST(vr_rows)}, {"Game", LIST(game_rows)}
};
enum { PAGE_COUNT = sizeof pages / sizeof *pages };

typedef struct {
    float r, g, b, a;
} Color;

static const Color text_color = {141, 173, 209, 1}, selected_text = {186, 214, 243, 1}, dim_text = {141, 173, 209, 0.38f};
static const Color prompt_text = {182, 188, 198, 1}, amber = {214, 164, 84, 1};
static const Color title_fill = {16, 26, 43, 0.97f}, list_fill = {22, 34, 50, 0.97f}, help_fill = {9, 15, 27, 0.97f};
static const Color border = {48, 76, 108, 0.85f}, highlight = {47, 114, 158, 0.96f};
static const Color shadow = {0, 0, 0, 0.55f};

typedef struct {
    MenuImage image;
    uint32_t* pixels;
    int width, height;
    float scale;
    HDC dc;
    HBITMAP bitmap;
    uint32_t* mask;
    int mask_width, mask_height;
    HFONT fonts[3];
} Canvas;

enum { CANVAS_FPS = MENU_TARGETS, CANVAS_COUNT };
enum { FONT_ROW, FONT_BODY, FONT_KEY };
enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

static const float LIST_X = 95, LIST_Y = 95, LIST_W = 480, HEADER_H = 33, ROW_H = 32;

static Canvas canvases[CANVAS_COUNT];
static volatile LONG is_open;
static volatile LONG pad_events;
static int page, selected[PAGE_COUNT];
static unsigned revision = 1, drawn[MENU_TARGETS];
static int recenter_requested, save_failed;
static int headset_active;
static char headset_text[64] = "Off";
static int output_width, output_height, output_fps;

static const Row* current_row(void)
{
    return &pages[page].rows[selected[page]];
}

static int row_enabled(const Row* row)
{
    return row->setting >= 0 && row->setting <= SETTING_VR ? 1 : headset_active;
}

static int needs_restart(const Row* row)
{
    if (row->setting < 0) return 0;
    int value = settings_get((Setting)row->setting), start = settings_at_start((Setting)row->setting);
    if (row->setting == SETTING_VR) return value != start;
    return row->setting == SETTING_FRAME_RATE && (value > 30) != (start > 30);
}

static void open_menu(int open)
{
    if (open == menu_is_open()) return;
    if (!open && !settings_save() && !save_failed) {
        save_failed = 1;
        revision++;
        return;
    }
    save_failed = 0;
    InterlockedExchange(&pad_events, 0);
    InterlockedExchange(&is_open, open);
    revision++;
}

static void change(int direction, int wrap)
{
    const Row* row = current_row();
    if (!row_enabled(row)) return;
    revision++;
    if (row->setting == RECENTER) {
        if (wrap) recenter_requested = 1;
        return;
    }
    int value = settings_get((Setting)row->setting), index = 0, exact = 0;
    while (index < row->count - 1 && row->choices[index].value != value) index++;
    exact = row->choices[index].value == value;
    if (exact) index += direction;
    else {
        for (index = 0; index < row->count && row->choices[index].value < value;) index++;
        if (direction < 0) index--;
    }
    if (wrap) index = (index + row->count) % row->count;
    if (index >= 0 && index < row->count) settings_set((Setting)row->setting, row->choices[index].value);
}

int menu_is_open(void)
{
    return InterlockedCompareExchange(&is_open, 0, 0) != 0;
}

void menu_input(MenuInput input)
{
    if (input == MENU_TOGGLE) {
        open_menu(!menu_is_open());
        return;
    }
    if (!menu_is_open()) return;
    int count = pages[page].count;
    revision++;
    switch (input) {
    case MENU_UP: selected[page] = (selected[page] + count - 1) % count; break;
    case MENU_DOWN: selected[page] = (selected[page] + 1) % count; break;
    case MENU_LEFT: change(-1, 0); break;
    case MENU_RIGHT: change(1, 0); break;
    case MENU_PREVIOUS: page = (page + PAGE_COUNT - 1) % PAGE_COUNT; break;
    case MENU_NEXT: page = (page + 1) % PAGE_COUNT; break;
    case MENU_SELECT: change(1, 1); break;
    default: open_menu(0); break;
    }
}

void menu_pad_input(uint16_t d1, uint16_t d2, int stick_x, int stick_y)
{
    static LONG previous;
    static ULONGLONG repeat_at;
    LONG now = 0;
    if ((d1 & (1u << 4)) || stick_y < 0x40) now |= 1 << MENU_UP;
    if ((d1 & (1u << 6)) || stick_y > 0xc0) now |= 1 << MENU_DOWN;
    if ((d1 & (1u << 7)) || stick_x < 0x40) now |= 1 << MENU_LEFT;
    if ((d1 & (1u << 5)) || stick_x > 0xc0) now |= 1 << MENU_RIGHT;
    if (d2 & (1u << 2)) now |= 1 << MENU_PREVIOUS;
    if (d2 & (1u << 3)) now |= 1 << MENU_NEXT;
    if (d2 & (1u << 6)) now |= 1 << MENU_SELECT;
    if (d2 & (1u << 5)) now |= 1 << MENU_CLOSE;
    LONG held = now & (1 << MENU_UP | 1 << MENU_DOWN | 1 << MENU_LEFT | 1 << MENU_RIGHT);
    ULONGLONG time = GetTickCount64();
    LONG events = now & ~previous;
    if (events) repeat_at = time + 400;
    else if (held && time >= repeat_at) {
        events = held;
        repeat_at = time + 110;
    }
    previous = now;
    if (events && menu_is_open()) InterlockedOr(&pad_events, events);
}

void menu_update(void)
{
    LONG events = InterlockedExchange(&pad_events, 0);
    for (int input = MENU_UP; input <= MENU_CLOSE; input++)
        if (events & (1 << input)) menu_input((MenuInput)input);
}

void menu_pointer(float x, float y, int click)
{
    if (!menu_is_open() || x < LIST_X || x >= LIST_X + LIST_W || y < LIST_Y) return;
    if (y < LIST_Y + HEADER_H) {
        if (click > 0 && x < LIST_X + LIST_W / 3) menu_input(MENU_PREVIOUS);
        else if (click > 0 && x > LIST_X + LIST_W * 2 / 3) menu_input(MENU_NEXT);
        return;
    }
    int row = (int)((y - LIST_Y - HEADER_H) / ROW_H);
    if (row >= pages[page].count) return;
    if (row != selected[page]) {
        selected[page] = row;
        revision++;
    }
    if (click) change(click, 1);
}

int menu_take_recenter(void)
{
    int requested = recenter_requested;
    recenter_requested = 0;
    return requested;
}

void menu_set_output(int width, int height, double fps)
{
    int rounded = (int)(fps + 0.5);
    if (width == output_width && height == output_height && rounded == output_fps) return;
    output_width = width;
    output_height = height;
    output_fps = rounded;
    revision++;
}

void menu_set_headset(int active, const char* text)
{
    headset_active = active;
    snprintf(headset_text, sizeof headset_text, "%s", text);
    revision++;
}

static HFONT make_font(float height, int weight)
{
    static int narrow = -1;
    int size = (int)(height + 0.5f);
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Bahnschrift Condensed");
    if (narrow < 0) {
        wchar_t face[LF_FACESIZE] = L"";
        SelectObject(dc, font);
        GetTextFaceW(dc, LF_FACESIZE, face);
        narrow = wcsncmp(face, L"Bahnschrift", 11) != 0;
    }
    DeleteDC(dc);
    if (!narrow) return font;
    DeleteObject(font);
    return CreateFontW(-size, (int)(height * 0.34f + 0.5f), 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                       CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Arial");
}

void menu_init(void)
{
    DeleteObject(make_font(16, FW_NORMAL));
}

static int prepare(Canvas* c, float width, float height, float scale, uint32_t clear)
{
    int w = (int)(width * scale + 0.5f), h = (int)(height * scale + 0.5f);
    if (c->pixels && c->width == w && c->height == h) {
        for (size_t i = 0; i < (size_t)w * h; i++) c->pixels[i] = clear;
        return 1;
    }
    if (!c->dc) c->dc = CreateCompatibleDC(NULL);
    int mask_width = w, mask_height = (int)(48 * scale) + 1;
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = mask_width, .biHeight = -mask_height,
                                     .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    void* bits = NULL;
    HBITMAP bitmap = c->dc ? CreateDIBSection(c->dc, &info, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
    uint32_t* pixels = bitmap ? VirtualAlloc(NULL, (size_t)w * h * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : NULL;
    if (!pixels) {
        if (bitmap) DeleteObject(bitmap);
        return 0;
    }
    SelectObject(c->dc, bitmap);
    if (c->bitmap) DeleteObject(c->bitmap);
    if (c->pixels) VirtualFree(c->pixels, 0, MEM_RELEASE);
    SelectObject(c->dc, GetStockObject(SYSTEM_FONT));
    for (int i = 0; i < 3; i++)
        if (c->fonts[i]) DeleteObject(c->fonts[i]);
    c->bitmap = bitmap;
    c->mask = bits;
    c->mask_width = mask_width;
    c->mask_height = mask_height;
    c->pixels = pixels;
    c->width = w;
    c->height = h;
    c->scale = scale;
    c->fonts[FONT_ROW] = make_font(23.5f * scale, FW_NORMAL);
    c->fonts[FONT_BODY] = make_font(20 * scale, FW_NORMAL);
    c->fonts[FONT_KEY] = make_font(16.5f * scale, FW_BOLD);
    for (size_t i = 0; i < (size_t)w * h; i++) pixels[i] = clear;
    SetBkColor(c->dc, RGB(0, 0, 0));
    SetTextColor(c->dc, RGB(255, 255, 255));
    return 1;
}

static uint32_t mix(uint32_t under, Color color, float coverage)
{
    float a = color.a * (coverage > 1 ? 1 : coverage), keep = 1 - a;
    float out_b = (under & 255) * keep + color.b * a, out_g = (under >> 8 & 255) * keep + color.g * a;
    float out_r = (under >> 16 & 255) * keep + color.r * a, out_a = (under >> 24) * keep + 255 * a;
    return (uint32_t)(out_a + 0.5f) << 24 | (uint32_t)(out_r + 0.5f) << 16 | (uint32_t)(out_g + 0.5f) << 8 |
           (uint32_t)(out_b + 0.5f);
}

static void blend(Canvas* c, int x, int y, Color color, float coverage)
{
    if (x < 0 || y < 0 || x >= c->width || y >= c->height || coverage <= 0) return;
    uint32_t* pixel = &c->pixels[(size_t)y * c->width + x];
    *pixel = mix(*pixel, color, coverage);
}

static int snap(const Canvas* c, float value)
{
    return (int)floorf(value * c->scale + 0.5f);
}

static int hair(const Canvas* c)
{
    int width = (int)(c->scale + 0.25f);
    return width < 1 ? 1 : width;
}

static void fill_pixels(Canvas* c, int x0, int y0, int x1, int y1, Color color)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->width) x1 = c->width;
    if (y1 > c->height) y1 = c->height;
    uint32_t under = 0, mixed = mix(0, color, 1);
    for (int y = y0; y < y1; y++)
        for (uint32_t* pixel = c->pixels + (size_t)y * c->width + x0, *end = pixel + (x1 - x0); pixel < end; pixel++) {
            if (*pixel != under) mixed = mix(under = *pixel, color, 1);
            *pixel = mixed;
        }
}

static void box(Canvas* c, float x, float y, float w, float h, Color inside)
{
    int x0 = snap(c, x), y0 = snap(c, y), x1 = snap(c, x + w), y1 = snap(c, y + h), t = hair(c);
    fill_pixels(c, x0 + t, y0 + t, x1 - t, y1 - t, inside);
    fill_pixels(c, x0, y0, x1, y0 + t, border);
    fill_pixels(c, x0, y1 - t, x1, y1, border);
    fill_pixels(c, x0, y0 + t, x0 + t, y1 - t, border);
    fill_pixels(c, x1 - t, y0 + t, x1, y1 - t, border);
}

static void line(Canvas* c, float x0, float y0, float x1, float y1, float width, Color color)
{
    float s = c->scale, half = width * s / 2;
    x0 *= s, y0 *= s, x1 *= s, y1 *= s;
    float dx = x1 - x0, dy = y1 - y0, length = dx * dx + dy * dy;
    for (int y = (int)(fminf(y0, y1) - half - 1); y <= (int)(fmaxf(y0, y1) + half + 1); y++)
        for (int x = (int)(fminf(x0, x1) - half - 1); x <= (int)(fmaxf(x0, x1) + half + 1); x++) {
            float px = x + 0.5f - x0, py = y + 0.5f - y0;
            float t = length > 0 ? fminf(fmaxf((px * dx + py * dy) / length, 0), 1) : 0;
            blend(c, x, y, color, half + 0.5f - hypotf(px - dx * t, py - dy * t));
        }
}

static void arrow(Canvas* c, float x, float y, float direction, Color color)
{
    line(c, x + 5 * direction, y, x, y - 5.5f, 1.1f, color);
    line(c, x + 5 * direction, y, x, y + 5.5f, 1.1f, color);
    line(c, x, y - 5.5f, x, y + 5.5f, 1.1f, color);
}

static void row_mark(Canvas* c, float x, float y, Color color)
{
    color.a *= 0.8f;
    line(c, x, y, x + 12, y, 1, color);
    line(c, x, y + 12, x + 12, y + 12, 1, color);
    line(c, x, y, x, y + 12, 1, color);
    line(c, x + 12, y, x + 12, y + 12, 1, color);
    color.a *= 0.7f;
    line(c, x + 2, y + 2, x + 7, y + 6, 0.9f, color);
    line(c, x + 7, y + 6, x + 2, y + 10, 0.9f, color);
}

static float text_width(const Canvas* c, int font, const char* text)
{
    wchar_t wide[160];
    SIZE size = {0, 0};
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 160) - 1;
    SelectObject(c->dc, c->fonts[font]);
    if (length > 0) GetTextExtentPoint32W(c->dc, wide, length, &size);
    return size.cx / c->scale;
}

static void write_text(Canvas* c, int font, float x, float middle, int align, Color color, const char* text)
{
    wchar_t wide[160];
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 160) - 1;
    if (length <= 0) return;
    if (align) x -= text_width(c, font, text) * (align == ALIGN_CENTER ? 0.5f : 1.0f);
    SelectObject(c->dc, c->fonts[font]);
    TEXTMETRICW metric;
    GetTextMetricsW(c->dc, &metric);
    RECT area = {0, 0, c->mask_width, c->mask_height};
    ExtTextOutW(c->dc, 2, 0, ETO_OPAQUE | ETO_CLIPPED, &area, wide, (UINT)length, NULL);
    GdiFlush();
    SIZE size;
    GetTextExtentPoint32W(c->dc, wide, length, &size);
    int left = snap(c, x) - 2, top = snap(c, middle) - (metric.tmAscent + metric.tmInternalLeading) / 2;
    int rows = metric.tmHeight < c->mask_height ? metric.tmHeight : c->mask_height;
    int columns = size.cx + 6 < c->mask_width ? size.cx + 6 : c->mask_width;
    for (int row = 0; row < rows; row++)
        for (int column = 0; column < columns; column++) {
            uint32_t value = c->mask[(size_t)row * c->mask_width + column] >> 8 & 255;
            if (value) blend(c, left + column, top + row, color, value / 255.0f);
        }
}

static float key_cap(Canvas* c, float x, float middle, const char* name)
{
    float width = fmaxf(text_width(c, FONT_KEY, name) + 14, 26), height = 20, s = c->scale, radius = 4 * s;
    float cx = (x + width / 2) * s, cy = middle * s, hx = width / 2 * s - radius, hy = height / 2 * s - radius;
    for (int py = (int)((middle - height / 2) * s) - 1; py <= (int)((middle + height / 2) * s) + 1; py++)
        for (int px = (int)(x * s) - 1; px <= (int)((x + width) * s) + 1; px++) {
            float dx = fmaxf(fabsf(px + 0.5f - cx) - hx, 0), dy = fmaxf(fabsf(py + 0.5f - cy) - hy, 0);
            float shade = 118 - 52 * ((py + 0.5f - cy) / (height * s) + 0.5f);
            blend(c, px, py, (Color){shade, shade + 3, shade + 8, 0.95f}, radius + 0.5f - hypotf(dx, dy));
        }
    write_text(c, FONT_KEY, x + width / 2, middle, ALIGN_CENTER, (Color){228, 232, 238, 1}, name);
    return width;
}

static void cross_button(Canvas* c, float x, float middle)
{
    float s = c->scale, cx = (x + 11) * s, cy = middle * s;
    for (int py = (int)(cy - 12 * s); py <= (int)(cy + 12 * s); py++)
        for (int px = (int)(cx - 12 * s); px <= (int)(cx + 12 * s); px++)
            blend(c, px, py, (Color){44, 47, 56, 0.95f}, 11 * s + 0.5f - hypotf(px + 0.5f - cx, py + 0.5f - cy));
    Color blue = {124, 140, 214, 1};
    line(c, x + 6.5f, middle - 4.5f, x + 15.5f, middle + 4.5f, 2, blue);
    line(c, x + 6.5f, middle + 4.5f, x + 15.5f, middle - 4.5f, 2, blue);
}

static void finish(Canvas* c, float x, float y)
{
    c->image.pixels = c->pixels;
    c->image.width = c->width;
    c->image.height = c->height;
    c->image.x = x;
    c->image.y = y;
    c->image.w = c->width / c->scale;
    c->image.h = c->height / c->scale;
    c->image.serial++;
}

static const char* value_text(const Row* row, char* buffer, size_t capacity)
{
    int value = settings_get((Setting)row->setting);
    for (int i = 0; i < row->count; i++)
        if (row->choices[i].value == value) return row->choices[i].name;
    if (row->setting == SETTING_FRAME_RATE) snprintf(buffer, capacity, "%d", value);
    else if (row->setting == SETTING_ANISOTROPY) snprintf(buffer, capacity, "%dx", value);
    else if (row->setting == SETTING_RENDER_SCALE)
        snprintf(buffer, capacity, "%d x %d", (int)(1.28 * value + 0.5), (int)(0.72 * value + 0.5));
    else if (row->setting == SETTING_VR_HUD_DISTANCE) snprintf(buffer, capacity, "%.3g m", value / 1000.0);
    else snprintf(buffer, capacity, "%d%%", value / 10);
    return buffer;
}

static void draw_menu(Canvas* c)
{
    const float right = LIST_X + LIST_W;
    box(c, LIST_X, 55, LIST_W, 31, title_fill);
    write_text(c, FONT_ROW, LIST_X + 8, 70.5f, ALIGN_LEFT, text_color, "[ SETTINGS ]");
    float close = right - 9 - text_width(c, FONT_ROW, "Close");
    write_text(c, FONT_ROW, close, 70.5f, ALIGN_LEFT, prompt_text, "Close");
    key_cap(c, close - 7 - fmaxf(text_width(c, FONT_KEY, "F4") + 14, 26), 70.5f, "F4");

    const Page* shown = &pages[page];
    box(c, LIST_X, LIST_Y, LIST_W, HEADER_H + ROW_H * shown->count + 1, list_fill);
    float header = LIST_Y + HEADER_H / 2;
    arrow(c, LIST_X + 13, header, -1, text_color);
    key_cap(c, LIST_X + 21, header, "L1");
    write_text(c, FONT_ROW, LIST_X + LIST_W / 2, header, ALIGN_CENTER, text_color, shown->name);
    key_cap(c, right - 47, header, "R1");
    arrow(c, right - 13, header, 1, text_color);
    int rule = snap(c, LIST_Y + HEADER_H);
    fill_pixels(c, snap(c, LIST_X) + hair(c), rule - hair(c), snap(c, right) - hair(c), rule, border);

    for (int i = 0; i < shown->count; i++) {
        const Row* row = &shown->rows[i];
        float top = LIST_Y + HEADER_H + ROW_H * i, middle = top + ROW_H / 2;
        int active = i == selected[page], enabled = row_enabled(row);
        Color color = !enabled ? dim_text : active ? selected_text : text_color;
        if (active) {
            Color bar = highlight;
            if (!enabled) bar.a = 0.35f;
            fill_pixels(c, snap(c, LIST_X) + 2 * hair(c), snap(c, top) + hair(c), snap(c, right) - 2 * hair(c),
                        snap(c, top + ROW_H), bar);
        }
        row_mark(c, LIST_X + 7.5f, middle - 6, color);
        write_text(c, FONT_ROW, LIST_X + 25, middle, ALIGN_LEFT, color, row->label);
        if (row->setting == RECENTER) {
            if (!active || !enabled) continue;
            cross_button(c, right - 147, middle);
            write_text(c, FONT_ROW, right - 118, middle, ALIGN_LEFT, selected_text, "Confirm");
            continue;
        }
        char buffer[32];
        write_text(c, FONT_ROW, right - 102, middle, ALIGN_CENTER, enabled && needs_restart(row) ? amber : color,
                   value_text(row, buffer, sizeof buffer));
        if (active && enabled) {
            arrow(c, right - 188, middle, -1, color);
            arrow(c, right - 16, middle, 1, color);
        }
    }

    const Row* row = current_row();
    box(c, 95, 509.5f, 753, 121, help_fill);
    char help[256];
    snprintf(help, sizeof help, "%s", row->help);
    char* second = strchr(help, '\n');
    if (second) *second++ = '\0';
    write_text(c, FONT_BODY, 102, 528, ALIGN_LEFT, text_color, help);
    if (second) write_text(c, FONT_BODY, 102, 555, ALIGN_LEFT, text_color, second);
    if (save_failed)
        write_text(c, FONT_BODY, 102, 611, ALIGN_LEFT, amber, "config.ini could not be saved. Close again to continue without saving.");
    else if (needs_restart(row))
        write_text(c, FONT_BODY, 102, 611, ALIGN_LEFT, amber, "Restart the game to apply this change.");

    char value[64];
    box(c, 864, 509.5f, 320, 121, help_fill);
    write_text(c, FONT_BODY, 871, 525, ALIGN_LEFT, text_color, "[ Display ]");
    snprintf(value, sizeof value, "%d x %d", output_width, output_height);
    write_text(c, FONT_BODY, 1177, 525, ALIGN_RIGHT, text_color, value);
    write_text(c, FONT_BODY, 871, 548, ALIGN_LEFT, text_color, "[ Frame Rate ]");
    snprintf(value, sizeof value, "%d", output_fps);
    write_text(c, FONT_BODY, 1177, 548, ALIGN_RIGHT, text_color, value);
    write_text(c, FONT_BODY, 871, 615, ALIGN_LEFT, text_color, "[ Headset ]");
    write_text(c, FONT_BODY, 1177, 615, ALIGN_RIGHT, text_color, headset_text);
}

static float canvas_scale(int height)
{
    float scale = height / 720.0f;
    return scale < 0.5f ? 0.5f : scale > 2.0f ? 2.0f : scale;
}

const MenuImage* menu_image(MenuTarget target, int height)
{
    if (!menu_is_open()) return NULL;
    Canvas* c = &canvases[target];
    float scale = canvas_scale(height);
    if (c->pixels && c->scale == scale && drawn[target] == revision) return &c->image;
    if (!prepare(c, 1280, 720, scale, 0x55000000)) return NULL;
    draw_menu(c);
    finish(c, 0, 0);
    drawn[target] = revision;
    return &c->image;
}

const MenuImage* menu_fps_image(int height)
{
    static int shown = -1;
    Canvas* c = &canvases[CANVAS_FPS];
    float scale = canvas_scale(height);
    if (c->pixels && c->scale == scale && shown == output_fps) return &c->image;
    if (!prepare(c, 100, 30, scale, 0)) return NULL;
    char text[24];
    snprintf(text, sizeof text, "%d FPS", output_fps);
    write_text(c, FONT_ROW, 97, 16, ALIGN_RIGHT, shadow, text);
    write_text(c, FONT_ROW, 96, 15, ALIGN_RIGHT, text_color, text);
    finish(c, 1172, 8);
    shown = output_fps;
    return &c->image;
}
