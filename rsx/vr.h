#pragma once
#include <stdint.h>

enum { VR_MATRICES = 4, VR_DRAW_VECTORS = 2 * VR_MATRICES * 4 + 2 * 3 + 3 };
typedef enum { VR_MONO, VR_SCENE, VR_PLANE } VrKind;
typedef enum { VR_AT_HUD, VR_AT_INFINITY, VR_OVER_VIEW } VrPlacement;

typedef struct {
    float orientation[4];
    float position[3];
    float left, right, up, down;
} VrEye;

typedef struct {
    float orientation[4];
    float position[3];
} VrPose;

typedef struct {
    VrPose head;
    float widen;
} VrCamera;

typedef struct {
    int in_world;
    int has_center;
    float x, y;
} VrItem;

enum { VR_CAMERA_MARK = 0x56524341, VR_ITEM_MARK = 0x56524954, VR_CAMERA_WORDS = sizeof(VrCamera) / 4 };

typedef struct {
    int immersive;
    VrEye eyes[2];
    float world_scale;
    float hud_distance;
    float hud_tan_x, hud_tan_y;
    float eye_distance;
} VrView;

typedef struct {
    float depth_slope, depth_offset;
    float zoom_x, zoom_y;
} VrProjection;

typedef struct {
    float scale_x, scale_y, offset_x, offset_y;
    float left, right, bottom, top;
    VrPlacement placement;
    float zoom_x, zoom_y;
} VrPlane;

typedef struct {
    float matrices[2][VR_MATRICES * 4][4];
    float plane[2][3][4];
    float clip[4];
    float point[4];
    float curve[4];
} VrDraw;

typedef struct {
    int count;
    int feeds_position;
    uint16_t base[VR_MATRICES];
    VrProjection projection[VR_MATRICES];
} VrMatrices;

typedef struct {
    float left, right, top, bottom;
} VrWindow;

typedef struct {
    VrKind kind;
    VrMatrices matrices;
    VrPlane plane;
    float up;
    int measures_light, keeps_light;
    VrWindow light;
} VrPlan;

void vr_find_matrices(uint64_t program, const uint32_t (*instructions)[4], uint32_t start,
                      const float (*constants)[4], VrMatrices* found);
int vr_fills_screen(const uint32_t (*instructions)[4], uint32_t start, const float (*constants)[4],
                    const float (*vertices)[16][4], int count);
void vr_eye_matrices(VrDraw* draw, const VrView* view, const VrMatrices* found,
                     const float (*constants)[4], float up);
void vr_eye_planes(VrDraw* draw, const VrView* view, const VrPlane* plane, float up);
float vr_point_scale(const VrView* view, float zoom_y);
int vr_light_window(const VrView* view, float zoom_x, float zoom_y, VrWindow* window);
void vr_cull_planes(const VrView* view, const float (*camera)[4], float (*planes)[4]);
void vr_head_pose(const VrView* view, VrPose* head);
void vr_see_from(VrView* view, const VrPose* camera);
void vr_straighten(float (*axes)[3]);
void vr_move_camera(const VrPose* head, float world_scale, float (*axes)[3], float* offset);
int vr_is_zoomed(float zoom_x, int was_zoomed);
void vr_receive_word(uint32_t word);
int vr_received_camera(VrCamera* camera);
const VrItem* vr_received_item(void);
uint32_t vr_pack_item(const VrItem* item);
void vr_shrink_plane(VrPlane* plane, const VrItem* item, float size, float up);
