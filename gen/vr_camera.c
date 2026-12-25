#include "ppu_runtime.h"
#include "settings.h"
#include "xr.h"

#include <math.h>
#include <string.h>
#include <windows.h>

enum {
    CAMERA_TABLE = 0xddddc8,
    CAMERA_MANAGER = 0xf1b668,
    CAMERAS = 5,
    CAMERA_SIZE = 0x230,
    PLANES_SIZE = 0x60,
    PROJECTION = 0x20,
    VIEW_MATRIX = 0xa0,
    RECENT = 8,
    MARKS = 16,
    FIRST_IDLE_SHAKE = 0x34,
    ITEM_TYPE_BITS = 3,
    DRAWER_STREAM = 0x1290
};

enum {
    TARGETS = 0x302cf8,
    TARGETS_ALONE = 0x302af0,
    TEAM_TARGETS = 0x35ad78,
    WATCHED_PLAYER = 0x355ea8,
    OTHER_PLAYERS = 0x355fc8,
    WATCHED_TARGETS = 0x357354,
    CROSSHAIR = 0x32c47c,
    LEAD_SIGHT = 0x31ce18,
    LOCKS = 0x31ce28,
    GUN_SIGHT = 0x31c448,
    BOMB_CIRCLE = 0x31c4c8,
    LASER_SIGHT = 0x31c474,
    ROCKET_SIGHT = 0x31c488,
    CANNON_SIGHT = 0x31c4b4,
    CHASE_AIM = 0x343638,
    CHASE = 0x31ceac,
    MISSION_TEXT = 0x34b008
};

typedef struct {
    float axes[3][3];
    VrCamera camera;
} Recent;

static const float SAME_CAMERA = 1e-3f;
static SRWLOCK guard = SRWLOCK_INIT;
static Recent recent[RECENT];
static uint32_t made;
static VrCamera marks[MARKS];

static void remember(const float (*axes)[3], const VrCamera* camera)
{
    AcquireSRWLockExclusive(&guard);
    Recent* entry = &recent[made++ % RECENT];
    memcpy(entry->axes, axes, sizeof entry->axes);
    entry->camera = *camera;
    ReleaseSRWLockExclusive(&guard);
}

static float difference(const Recent* entry, const float (*axes)[3])
{
    float largest = 0;
    for (int i = 0; i < 9; i++) {
        float apart = fabsf(entry->axes[i / 3][i % 3] - axes[i / 3][i % 3]);
        if (!(apart <= largest)) largest = apart;
    }
    return largest;
}

static int followed_camera(uint8_t* base, uint32_t index, VrCamera* camera)
{
    uint32_t view = PPU_LW(base, CAMERA_TABLE) + index * CAMERA_SIZE + VIEW_MATRIX;
    float axes[3][3], nearest = SAME_CAMERA;
    int found = 0;
    for (uint32_t i = 0; i < 9; i++) axes[i / 3][i % 3] = PPU_LFS(base, view + (i % 3 * 4 + i / 3) * 4);
    AcquireSRWLockShared(&guard);
    for (uint32_t i = 1; i <= RECENT; i++) {
        const Recent* entry = &recent[(made - i) % RECENT];
        float apart = difference(entry, axes);
        if (!(apart < nearest)) continue;
        nearest = apart;
        *camera = entry->camera;
        found = 1;
    }
    ReleaseSRWLockShared(&guard);
    return found && camera->widen > 0;
}

static float widening(const VrView* view, float reach)
{
    static const float widest = 2;
    float edge = 0;
    for (int e = 0; e < 2; e++) edge = fmaxf(edge, fmaxf(-view->eyes[e].left, view->eyes[e].right));
    return fminf(fmaxf(edge * 9 / 16 / reach, 1), widest);
}

void ppu_vr_follow_head(uint8_t* base)
{
    static int zoomed;
    uint32_t output = PPU_LW(base, CAMERA_MANAGER) + 0x10;
    float axes[3][3], offset[3], reach = tanf(PPU_LFS(base, output + 0x90) / 2);
    VrCamera camera = {{{0, 0, 0, 1}, {0, 0, 0}}, 0};
    VrView view;
    for (uint32_t i = 0; i < 9; i++) axes[i / 3][i % 3] = PPU_LFS(base, output + 0x30 + i / 3 * 16 + i % 3 * 4);
    for (uint32_t i = 0; i < 3; i++) offset[i] = PPU_LFS(base, output + 0x60 + i * 4);
    if (!(reach > 0.01f && reach < 10.0f)) return;
    zoomed = vr_is_zoomed(9.0f / 16.0f / reach, zoomed);
    if (!zoomed && xr_predict_view(&view)) {
        vr_head_pose(&view, &camera.head);
        vr_straighten(axes);
        camera.widen = widening(&view, reach);
        vr_move_camera(&camera.head, view.world_scale, axes, offset);
        for (uint32_t i = 0; i < 9; i++) PPU_STFS(base, output + 0x30 + i / 3 * 16 + i % 3 * 4, axes[i / 3][i % 3]);
        for (uint32_t i = 0; i < 3; i++) PPU_STFS(base, output + 0x60 + i * 4, offset[i]);
    }
    remember(axes, &camera);
}

void ppu_vr_widen_projection(uint8_t* base)
{
    uint32_t cameras = PPU_LW(base, CAMERA_TABLE);
    for (uint32_t c = 0; c < CAMERAS; c++) {
        VrCamera camera;
        if (!followed_camera(base, c, &camera)) continue;
        for (uint32_t i = 0; i < 4; i++) {
            uint32_t zoom = cameras + c * CAMERA_SIZE + PROJECTION + i / 2 * 0x40 + i % 2 * 0x14;
            PPU_STFS(base, zoom, PPU_LFS(base, zoom) / camera.widen);
        }
    }
}

uint32_t ppu_vr_mark_camera(uint8_t* base)
{
    static uint32_t used;
    VrCamera camera;
    if (!followed_camera(base, 0, &camera)) return 0;
    uint32_t mark = used++ % MARKS;
    marks[mark] = camera;
    return mark + 1;
}

static int write_mark(const PPUContext* ctx, uint8_t* base, uint32_t stream, uint32_t mark, const void* words, uint32_t count)
{
    uint32_t size = (count + 2) * 4;
    if (PPU_LW(base, stream + 8) + size > PPU_LW(base, stream + 4)) {
        PPUContext call = *ctx;
        uint32_t refill = PPU_LW(base, stream + 12);
        PPCFunc run = ppu_lookup(PPU_LW(base, refill));
        if (!run) return 0;
        call.r[2] = PPU_LW(base, refill + 4);
        call.r[3] = stream;
        call.r[4] = count + 2;
        run(&call, base);
        if ((int32_t)call.r[3]) return 0;
    }
    uint32_t to = PPU_LW(base, stream + 8);
    PPU_STW(base, to, 0x40000100 | (count + 1) << 18);
    PPU_STW(base, to + 4, mark);
    for (uint32_t i = 0; i < count; i++) PPU_STW(base, to + 8 + i * 4, ((const uint32_t*)words)[i]);
    PPU_STW(base, stream + 8, to + size);
    return 1;
}

void ppu_vr_write_camera(const PPUContext* ctx, uint8_t* base)
{
    uint32_t mark = (uint32_t)ctx->r[4] - 1;
    if (mark < MARKS) write_mark(ctx, base, (uint32_t)ctx->r[3], VR_CAMERA_MARK, &marks[mark], VR_CAMERA_WORDS);
}

static int find_marker(uint8_t* base, uint32_t frame, VrItem* item)
{
    static const struct { uint32_t return_address, center; } markers[] = {
        {TARGETS, 0xd8}, {TARGETS_ALONE, 0xd8}, {TEAM_TARGETS, 0}, {WATCHED_PLAYER, 0x90},
        {OTHER_PLAYERS, 0x90}, {WATCHED_TARGETS, 0}, {CROSSHAIR, 0}, {LEAD_SIGHT, 0}, {LOCKS, 0}, {GUN_SIGHT, 0},
        {BOMB_CIRCLE, 0x84}, {LASER_SIGHT, 0}, {ROCKET_SIGHT, 0}, {CANNON_SIGHT, 0},
        {CHASE_AIM, 0x88}, {CHASE, 0}, {MISSION_TEXT, 0x180}};
    for (int depth = 0; depth < 8; depth++) {
        uint32_t caller = (uint32_t)PPU_LD(base, frame);
        if (caller <= frame) return 0;
        uint32_t return_address = (uint32_t)PPU_LD(base, caller + 16);
        for (int i = 0; i < (int)(sizeof markers / sizeof *markers); i++) {
            if (markers[i].return_address != return_address) continue;
            uint32_t center = markers[i].center;
            *item = (VrItem){1, center != 0, 0, 0};
            if (!center) return 1;
            item->x = PPU_LFS(base, frame + center);
            item->y = PPU_LFS(base, frame + center + 4);
            return 1;
        }
        frame = caller;
    }
    return 0;
}

static void tag(const PPUContext* ctx, uint8_t* base, uint32_t place)
{
    VrItem item;
    uint32_t at = (uint32_t)ctx->r[4];
    if (!xr_is_immersive() || !find_marker(base, (uint32_t)ctx->r[1], &item)) return;
    if (!item.has_center && place) {
        item.x = PPU_LFS(base, at + place);
        item.y = PPU_LFS(base, at + place + 4);
        item.has_center = item.x != 0 || item.y != 0;
    }
    PPU_STW(base, at, PPU_LW(base, at) | vr_pack_item(&item) << ITEM_TYPE_BITS);
}

static void place_item(const PPUContext* ctx, uint8_t* base, uint64_t drawer, uint32_t tag)
{
    static uint32_t placed;
    if (tag == placed) return;
    uint32_t stream = PPU_LW(base, (uint32_t)drawer + DRAWER_STREAM);
    if (write_mark(ctx, base, stream, VR_ITEM_MARK, &tag, 1)) placed = tag;
}

static uint32_t begin_item(const PPUContext* ctx, uint8_t* base, uint64_t drawer, uint64_t item)
{
    uint32_t word = PPU_LW(base, (uint32_t)item);
    place_item(ctx, base, drawer, word >> ITEM_TYPE_BITS);
    return word & ((1 << ITEM_TYPE_BITS) - 1);
}

void ppu_vr_tag_item(const PPUContext* ctx, uint8_t* base)
{
    tag(ctx, base, 0x40);
}

void ppu_vr_tag_text(const PPUContext* ctx, uint8_t* base)
{
    tag(ctx, base, 0);
}

uint32_t ppu_vr_begin_item(const PPUContext* ctx, uint8_t* base)
{
    return begin_item(ctx, base, ctx->r[26], ctx->r[23]);
}

uint32_t ppu_vr_begin_text(const PPUContext* ctx, uint8_t* base)
{
    return begin_item(ctx, base, ctx->r[19], ctx->r[30]);
}

void ppu_vr_end_items(const PPUContext* ctx, uint8_t* base)
{
    place_item(ctx, base, ctx->r[26], 0);
}

void ppu_vr_end_texts(const PPUContext* ctx, uint8_t* base)
{
    place_item(ctx, base, ctx->r[19], 0);
}

int ppu_vr_is_steady(void)
{
    return xr_is_immersive();
}

int ppu_vr_skips_shake(const PPUContext* ctx)
{
    return ctx->r[28] >= FIRST_IDLE_SHAKE && xr_is_immersive();
}

int ppu_vr_widen_culling(const PPUContext* ctx, uint8_t* base)
{
    VrCamera seen;
    VrView view;
    if (!xr_predict_view(&view)) return 0;
    if (followed_camera(base, 0, &seen)) vr_see_from(&view, &seen.head);
    uint32_t cameras = PPU_LW(base, (uint32_t)ctx->r[24]) + VIEW_MATRIX;
    uint32_t table = (uint32_t)ctx->r[30] - CAMERAS * PLANES_SIZE;
    for (uint32_t c = 0; c < CAMERAS; c++) {
        uint32_t from = cameras + c * CAMERA_SIZE, to = table + c * PLANES_SIZE;
        float camera[4][4], planes[6][4];
        for (uint32_t i = 0; i < 16; i++) camera[i / 4][i % 4] = PPU_LFS(base, from + i * 4);
        for (uint32_t i = 0; i < 24; i++) planes[i / 4][i % 4] = PPU_LFS(base, to + i * 4);
        if (!isfinite(planes[0][0]) || !isfinite(planes[4][3]) || !isfinite(camera[3][0])) continue;
        vr_cull_planes(&view, camera, planes);
        for (uint32_t i = 0; i < 24; i++) PPU_STFS(base, to + i * 4, planes[i / 4][i % 4]);
    }
    return 0;
}
