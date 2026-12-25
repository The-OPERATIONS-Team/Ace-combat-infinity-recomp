#include "vr.h"
#include "vp_decode.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CONSTANTS = 468, WORDS = (CONSTANTS + 63) / 64, PROGRAMS = 2048, CANDIDATES = 48 };

typedef struct {
    uint64_t bits[WORDS];
} Set;

typedef struct {
    uint64_t key;
    int count;
    uint16_t base[CANDIDATES];
    uint8_t feeds_position[CANDIDATES];
} Program;

static Program* programs[PROGRAMS];

static int contains(const Set* set, int index)
{
    return set->bits[index >> 6] >> (index & 63) & 1;
}

static int contains_four(const Set* set, int base)
{
    return contains(set, base) && contains(set, base + 1) && contains(set, base + 2) && contains(set, base + 3);
}

static void merge(Set* into, const Set* from)
{
    for (int i = 0; i < WORDS; i++) into->bits[i] |= from->bits[i];
}

static int source_mask(const VpInstr* in, int scalar)
{
    if (scalar) return 4;
    switch (in->vec_op) {
    case VPV_MOV: case VPV_ARL: case VPV_ARR: case VPV_FRC: case VPV_FLR: case VPV_SSG: case VPV_TXL: return 1;
    case VPV_SFL: case VPV_STR: return 0;
    case VPV_ADD: return 5;
    case VPV_MAD: return 7;
    default: return 3;
    }
}

static void analyse(const uint32_t (*instructions)[4], uint32_t start, Program* program)
{
    static VpInstr decoded[512];
    Set temporaries[64] = {0}, position = {0}, used = {0};
    int count = 0, branches = 0;
    for (uint32_t i = start; i < 512; i++) {
        vp_decode_instr(instructions[i], &decoded[count]);
        if (decoded[count].sca_op == VPS_BRI) branches = 1;
        if (decoded[count++].end) break;
    }
    for (int pass = 0; pass <= branches; pass++) {
        for (int i = 0; i < count; i++) {
            const VpInstr* in = &decoded[i];
            for (int scalar = 0; scalar < 2; scalar++) {
                int op = scalar ? in->sca_op : in->vec_op;
                if (!op || (scalar && op == VPS_BRI)) continue;
                Set sources = {0};
                int slots = source_mask(in, scalar);
                for (int s = 0; s < 3; s++) {
                    const VpSrc* source = &in->src[s];
                    if (!(slots >> s & 1)) continue;
                    if (source->reg_type == VP_SRC_TEMP) merge(&sources, &temporaries[source->tmp_idx & 63]);
                    if (source->reg_type == VP_SRC_CONST && !in->index_const && in->const_idx < CONSTANTS) {
                        sources.bits[in->const_idx >> 6] |= 1ull << (in->const_idx & 63);
                        used.bits[in->const_idx >> 6] |= 1ull << (in->const_idx & 63);
                    }
                }
                if (!scalar && (op == VPV_ARL || op == VPV_ARR)) continue;
                int whole = (scalar ? in->sca_mask : in->vec_mask) == 15 && !in->cond_test && !branches;
                int temporary = scalar ? in->sca_dst_tmp : in->dst_tmp;
                int output = scalar ? !in->vec_result : in->vec_result;
                Set* targets[2] = {temporary != 63 ? &temporaries[temporary] : NULL,
                                   output && in->out_reg == 0 ? &position : NULL};
                for (int t = 0; t < 2; t++) {
                    if (!targets[t]) continue;
                    if (whole) *targets[t] = sources;
                    else merge(targets[t], &sources);
                }
            }
        }
    }
    for (int base = 0; base + 3 < CONSTANTS && program->count < CANDIDATES; base++) {
        if (!contains_four(&used, base)) continue;
        program->base[program->count] = (uint16_t)base;
        program->feeds_position[program->count++] = (uint8_t)contains_four(&position, base);
    }
}

static const Program* program_for(uint64_t key, const uint32_t (*instructions)[4], uint32_t start)
{
    static Program scratch;
    key ^= (uint64_t)start << 48;
    for (uint32_t probe = 0; probe < PROGRAMS; probe++) {
        Program** slot = &programs[(key + probe) % PROGRAMS];
        if (*slot && (*slot)->key != key) continue;
        if (!*slot) {
            Program* made = calloc(1, sizeof *made);
            if (!made) break;
            made->key = key;
            analyse(instructions, start, made);
            *slot = made;
        }
        return *slot;
    }
    memset(&scratch, 0, sizeof scratch);
    analyse(instructions, start, &scratch);
    return &scratch;
}

static float dot3(const float* a, const float* b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static int read_projection(const float (*rows)[4], VrProjection* projection)
{
    int main_row = 0;
    for (int i = 1; i < 3; i++)
        if (fabsf(rows[i][3]) > fabsf(rows[main_row][3])) main_row = i;
    float largest = fabsf(rows[main_row][3]);
    if (!(largest > 1e-6f) || !(largest < 1e6f)) return 0;
    float slope = rows[main_row][2] / rows[main_row][3];
    if (!((slope > -0.05f && slope < -1e-9f) || (slope > 0.95f && slope < 1.05f))) return 0;
    for (int i = 0; i < 3; i++)
        if (!(fabsf(rows[i][2] - slope * rows[i][3]) <= 1e-3f * fabsf(slope) * largest)) return 0;
    float offset = (float)((double)rows[3][2] - (double)slope * rows[3][3]);
    if (!(fabsf(offset) > 1e-3f && fabsf(offset) < 10.0f)) return 0;

    float axes[3][3];
    static const int column[3] = {0, 1, 3};
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 3; i++) axes[a][i] = rows[i][column[a]];
    float width = sqrtf(dot3(axes[0], axes[0])), height = sqrtf(dot3(axes[1], axes[1]));
    float depth = sqrtf(dot3(axes[2], axes[2]));
    if (!(width > 0.0f && height > 0.0f && depth > 0.0f)) return 0;
    if (fabsf(dot3(axes[0], axes[1])) > 4e-3f * width * height ||
        fabsf(dot3(axes[0], axes[2])) > 4e-3f * width * depth ||
        fabsf(dot3(axes[1], axes[2])) > 4e-3f * height * depth) return 0;
    if (fabsf(height / width - 16.0f / 9.0f) > 0.02f) return 0;
    *projection = (VrProjection){slope, offset, width / depth, height / depth};
    return 1;
}

void vr_find_matrices(uint64_t program, const uint32_t (*instructions)[4], uint32_t start,
                      const float (*constants)[4], VrMatrices* found)
{
    const Program* known = program_for(program, instructions, start);
    int next = 0;
    found->count = found->feeds_position = 0;
    for (int i = 0; i < known->count && found->count < VR_MATRICES; i++) {
        int base = known->base[i];
        if (base < next || !read_projection(constants + base, &found->projection[found->count])) continue;
        found->base[found->count++] = (uint16_t)base;
        found->feeds_position |= known->feeds_position[i];
        next = base + 4;
    }
}

static void read_source(const VpInstr* in, int slot, const float (*temporaries)[4], const float (*vertex)[4],
                        const float (*constants)[4], float* out)
{
    static const float zero[4];
    const VpSrc* source = &in->src[slot];
    const float* from = source->reg_type == VP_SRC_TEMP ? temporaries[source->tmp_idx & 63]
                      : source->reg_type == VP_SRC_INPUT ? vertex[in->input_idx & 15]
                      : source->reg_type == VP_SRC_CONST && in->const_idx < CONSTANTS ? constants[in->const_idx] : zero;
    for (int i = 0; i < 4; i++) {
        float value = from[source->swz[i]];
        if (source->reg_type == VP_SRC_CONST && in->index_const) value = NAN;
        if (source->reg_type == VP_SRC_INPUT && in->index_input) value = NAN;
        if (source->abs) value = fabsf(value);
        out[i] = source->neg ? -value : value;
    }
}

static void run_vector(const VpInstr* in, const float s[3][4], float* out)
{
    float sum = 0;
    switch (in->vec_op) {
    case VPV_DP3: case VPV_DPH: case VPV_DP4:
        sum = dot3(s[0], s[1]) + (in->vec_op == VPV_DPH ? s[1][3] : in->vec_op == VPV_DP4 ? s[0][3] * s[1][3] : 0.0f);
        for (int i = 0; i < 4; i++) out[i] = sum;
        return;
    default: break;
    }
    for (int i = 0; i < 4; i++) {
        float a = s[0][i], b = s[1][i], c = s[2][i];
        int compares = in->vec_op >= VPV_MIN && in->vec_op <= VPV_SGE;
        compares |= in->vec_op == VPV_SEQ || (in->vec_op >= VPV_SGT && in->vec_op <= VPV_SNE);
        if ((compares && isnan(b)) || ((compares || in->vec_op == VPV_SSG) && isnan(a))) {
            out[i] = NAN;
            continue;
        }
        switch (in->vec_op) {
        case VPV_MOV: out[i] = a; break;
        case VPV_MUL: out[i] = a * b; break;
        case VPV_ADD: out[i] = a + c; break;
        case VPV_MAD: out[i] = a * b + c; break;
        case VPV_MIN: out[i] = fminf(a, b); break;
        case VPV_MAX: out[i] = fmaxf(a, b); break;
        case VPV_SLT: out[i] = a < b; break;
        case VPV_SGE: out[i] = a >= b; break;
        case VPV_SEQ: out[i] = a == b; break;
        case VPV_SGT: out[i] = a > b; break;
        case VPV_SLE: out[i] = a <= b; break;
        case VPV_SNE: out[i] = a != b; break;
        case VPV_SFL: out[i] = 0; break;
        case VPV_STR: out[i] = 1; break;
        case VPV_FRC: out[i] = a - floorf(a); break;
        case VPV_FLR: out[i] = floorf(a); break;
        case VPV_SSG: out[i] = (float)((a > 0) - (a < 0)); break;
        default: out[i] = NAN; break;
        }
    }
}

static void run_scalar(const VpInstr* in, float x, float* out)
{
    float value;
    switch (in->sca_op) {
    case VPS_MOV: value = x; break;
    case VPS_RCP: case VPS_RCC: value = 1.0f / x; break;
    case VPS_RSQ: value = 1.0f / sqrtf(fabsf(x)); break;
    case VPS_EXP: case VPS_EX2: value = exp2f(x); break;
    case VPS_LOG: case VPS_LG2: value = log2f(fabsf(x)); break;
    case VPS_SIN: value = sinf(x); break;
    case VPS_COS: value = cosf(x); break;
    default: value = NAN; break;
    }
    for (int i = 0; i < 4; i++) out[i] = value;
}

static void run_position(const VpInstr* program, int count, const float (*constants)[4],
                        const float (*vertex)[4], float* position)
{
    float temporaries[64][4] = {{0}};
    memcpy(position, (float[4]){0, 0, 0, 1}, 16);
    for (int i = 0; i < count; i++) {
        const VpInstr* in = &program[i];
        float s[3][4], results[2][4];
        for (int slot = 0; slot < 3; slot++) read_source(in, slot, temporaries, vertex, constants, s[slot]);
        if (in->vec_op) run_vector(in, s, results[0]);
        if (in->sca_op) run_scalar(in, s[2][0], results[1]);
        for (int scalar = 0; scalar < 2; scalar++) {
            if (!(scalar ? in->sca_op : in->vec_op)) continue;
            if (!scalar && (in->vec_op == VPV_ARL || in->vec_op == VPV_ARR)) continue;
            int mask = scalar ? in->sca_mask : in->vec_mask;
            int temporary = scalar ? in->sca_dst_tmp : in->dst_tmp;
            int output = scalar ? !in->vec_result : in->vec_result;
            for (int k = 0; k < 4; k++) {
                if (!(mask & 8 >> k)) continue;
                float value = in->cond_test ? NAN : results[scalar][k];
                if (in->saturate && !isnan(value)) value = fminf(fmaxf(value, 0.0f), 1.0f);
                if (temporary != 63) temporaries[temporary][k] = value;
                if (output && in->out_reg == 0) position[k] = value;
            }
        }
    }
}

int vr_fills_screen(const uint32_t (*instructions)[4], uint32_t start, const float (*constants)[4],
                    const float (*vertices)[16][4], int count)
{
    VpInstr program[32];
    int length = 0, ended = 0;
    for (uint32_t i = start; i < 512 && length < 32 && !ended; i++) {
        vp_decode_instr(instructions[i], &program[length]);
        if (program[length].sca_op == VPS_BRI) return 0;
        ended = program[length++].end;
    }
    if (!ended) return 0;
    float low[2] = {1e9f, 1e9f}, high[2] = {-1e9f, -1e9f};
    for (int v = 0; v < count; v++) {
        float position[4];
        run_position(program, length, constants, vertices[v], position);
        if (!(position[3] > 0.0f) || isnan(position[0]) || isnan(position[1])) return 0;
        for (int i = 0; i < 2; i++) {
            low[i] = fminf(low[i], position[i] / position[3]);
            high[i] = fmaxf(high[i], position[i] / position[3]);
        }
    }
    return low[0] <= -0.99f && low[1] <= -0.99f && high[0] >= 0.99f && high[1] >= 0.99f;
}

static void to_eye(const VrEye* eye, const float* point, float w, float unit, float up, float* clip)
{
    double x = eye->orientation[0], y = eye->orientation[1], z = eye->orientation[2], s = eye->orientation[3];
    double p[3], q[3];
    for (int i = 0; i < 3; i++) p[i] = point[i] - (double)eye->position[i] * unit * w;
    q[0] = (1 - 2 * (y * y + z * z)) * p[0] + 2 * (x * y + z * s) * p[1] + 2 * (x * z - y * s) * p[2];
    q[1] = 2 * (x * y - z * s) * p[0] + (1 - 2 * (x * x + z * z)) * p[1] + 2 * (y * z + x * s) * p[2];
    q[2] = 2 * (x * z + y * s) * p[0] + 2 * (y * z - x * s) * p[1] + (1 - 2 * (x * x + y * y)) * p[2];
    double ahead = -q[2];
    clip[0] = (float)((2 * q[0] - (eye->right + eye->left) * ahead) / (eye->right - eye->left));
    clip[1] = (float)(up * (2 * q[1] - (eye->up + eye->down) * ahead) / (eye->up - eye->down));
    clip[3] = (float)ahead;
}

static float screen_shift(const VrView* view, int eye)
{
    return (eye ? 0.5f : -0.5f) * view->eye_distance / (view->hud_distance * view->hud_tan_x);
}

void vr_eye_matrices(VrDraw* draw, const VrView* view, const VrMatrices* found,
                     const float (*constants)[4], float up)
{
    for (int m = 0; m < found->count; m++) {
        const VrProjection* projection = &found->projection[m];
        float screen_depth = view->hud_distance / view->world_scale * projection->zoom_x * view->hud_tan_x;
        for (int row = 0; row < 4; row++) {
            const float* from = constants[found->base[m] + row];
            float point[3] = {from[0] / projection->zoom_x, up * from[1] / projection->zoom_y, -from[3]};
            float w = row == 3 ? 1.0f : 0.0f;
            for (int e = 0; e < 2; e++) {
                float* to = draw->matrices[e][m * 4 + row];
                if (!view->immersive) {
                    memcpy(to, from, 16);
                    to[0] += screen_shift(view, e) * (from[3] - screen_depth * w);
                    continue;
                }
                to_eye(&view->eyes[e], point, w, 1.0f / view->world_scale, up, to);
                to[2] = projection->depth_slope * to[3] + projection->depth_offset * w;
            }
        }
    }
}

static void cover_view(const VrView* view, int e, const float in[3], float up, float clip[4])
{
    const VrEye *a = &view->eyes[0], *b = &view->eyes[1], *eye = &view->eyes[e];
    float left = fminf(a->left, b->left), right = fmaxf(a->right, b->right);
    float down = fminf(a->down, b->down), top = fmaxf(a->up, b->up);
    float x = left * in[2] + (right - left) * (in[0] + in[2]) / 2;
    float y = down * in[2] + (top - down) * (up * in[1] + in[2]) / 2;
    clip[0] = 2 * (x - eye->left * in[2]) / (eye->right - eye->left) - in[2];
    clip[1] = up * (2 * (y - eye->down * in[2]) / (eye->up - eye->down) - in[2]);
    clip[3] = in[2];
}

void vr_eye_planes(VrDraw* draw, const VrView* view, const VrPlane* plane, float up)
{
    int far_away = plane->placement == VR_AT_INFINITY;
    float distance = far_away ? 1.0f : view->hud_distance;
    float reach_x = far_away ? 1.0f / plane->zoom_x : view->hud_tan_x;
    float reach_y = far_away ? 1.0f / plane->zoom_y : view->hud_tan_y;
    const float inputs[3][3] = {{plane->scale_x, 0, 0}, {0, plane->scale_y, 0}, {plane->offset_x, plane->offset_y, 1}};
    static const int column[3] = {0, 1, 3};
    int curved = view->immersive && plane->placement == VR_AT_HUD;
    memset(draw->curve, 0, sizeof draw->curve);
    if (curved) {
        draw->curve[0] = plane->scale_x * reach_x;
        draw->curve[1] = plane->scale_y * reach_y;
        draw->curve[2] = plane->offset_x * reach_x;
        draw->curve[3] = plane->offset_y * reach_y;
    }
    for (int e = 0; e < 2; e++) {
        for (int i = 0; i < 3; i++) {
            const float* in = inputs[i];
            float clip[4] = {in[0], in[1], 0, in[2]};
            if (!view->immersive && far_away) clip[0] += screen_shift(view, e) * in[2];
            if (view->immersive && plane->placement == VR_OVER_VIEW) cover_view(view, e, in, up, clip);
            else if (view->immersive) {
                float point[3] = {in[0] * reach_x * distance, up * in[1] * reach_y * distance, -in[2] * distance};
                to_eye(&view->eyes[e], point, far_away ? 0.0f : in[2], 1.0f, up, clip);
            }
            for (int row = 0; row < 3; row++) draw->plane[e][row][column[i]] = clip[column[row]];
        }
        float aside[4] = {0};
        if (curved) to_eye(&view->eyes[e], (float[3]){0, 0, 0}, 1.0f, 1.0f, up, aside);
        for (int row = 0; row < 3; row++) draw->plane[e][row][2] = aside[column[row]];
    }
    draw->clip[0] = plane->left;
    draw->clip[1] = plane->right;
    draw->clip[2] = plane->bottom;
    draw->clip[3] = plane->top;
}

float vr_point_scale(const VrView* view, float zoom_y)
{
    const VrEye* eye = &view->eyes[0];
    return view->immersive ? 2.0f / (zoom_y * (eye->up - eye->down)) : 1.0f;
}

static void turn(const float* q, const float* v, float* out)
{
    float x = 2 * (q[1] * v[2] - q[2] * v[1]), y = 2 * (q[2] * v[0] - q[0] * v[2]), z = 2 * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * x + q[1] * z - q[2] * y;
    out[1] = v[1] + q[3] * y + q[2] * x - q[0] * z;
    out[2] = v[2] + q[3] * z + q[0] * y - q[1] * x;
}

static void turn_back(const float* q, const float* v, float* out)
{
    turn((float[4]){-q[0], -q[1], -q[2], q[3]}, v, out);
}

void vr_head_pose(const VrView* view, VrPose* head)
{
    const VrEye *a = &view->eyes[0], *b = &view->eyes[1];
    float same_side = 0, length = 0;
    for (int i = 0; i < 4; i++) same_side += a->orientation[i] * b->orientation[i];
    for (int i = 0; i < 4; i++) {
        head->orientation[i] = a->orientation[i] + (same_side < 0 ? -b->orientation[i] : b->orientation[i]);
        length += head->orientation[i] * head->orientation[i];
    }
    for (int i = 0; i < 4; i++) head->orientation[i] /= sqrtf(length);
    for (int i = 0; i < 3; i++) head->position[i] = (a->position[i] + b->position[i]) / 2;
}

void vr_see_from(VrView* view, const VrPose* camera)
{
    const float* q = camera->orientation;
    for (int e = 0; e < 2; e++) {
        float* p = view->eyes[e].orientation;
        float x = p[0], y = p[1], z = p[2], w = p[3], offset[3];
        p[0] = q[3] * x - q[0] * w - q[1] * z + q[2] * y;
        p[1] = q[3] * y + q[0] * z - q[1] * w - q[2] * x;
        p[2] = q[3] * z - q[0] * y + q[1] * x - q[2] * w;
        p[3] = q[3] * w + q[0] * x + q[1] * y + q[2] * z;
        for (int i = 0; i < 3; i++) offset[i] = view->eyes[e].position[i] - camera->position[i];
        turn_back(q, offset, view->eyes[e].position);
    }
}

void vr_straighten(float (*axes)[3])
{
    for (int row = 2; row >= 0; row--) {
        for (int other = 2; other > row; other--) {
            float along = dot3(axes[row], axes[other]);
            for (int i = 0; i < 3; i++) axes[row][i] -= along * axes[other][i];
        }
        float length = sqrtf(dot3(axes[row], axes[row]));
        if (length > 0) for (int i = 0; i < 3; i++) axes[row][i] /= length;
    }
}

void vr_move_camera(const VrPose* head, float world_scale, float (*axes)[3], float* offset)
{
    float turned[3][3];
    for (int row = 0; row < 3; row++) {
        float direction[3] = {row == 0, row == 1, row == 2};
        turn(head->orientation, direction, direction);
        for (int i = 0; i < 3; i++)
            turned[row][i] = direction[0] * axes[0][i] + direction[1] * axes[1][i] + direction[2] * axes[2][i];
    }
    for (int i = 0; i < 3; i++)
        for (int row = 0; row < 3; row++) offset[i] += axes[row][i] * head->position[row] / world_scale;
    memcpy(axes, turned, sizeof turned);
}

int vr_is_zoomed(float zoom_x, int was_zoomed)
{
    return zoom_x > (was_zoomed ? 2.2f : 2.4f);
}

void vr_shrink_plane(VrPlane* plane, const VrItem* item, float size, float up)
{
    if (!item->has_center) return;
    float x = item->x / 640 - 1, y = up * (1 - item->y / 360);
    plane->scale_x *= size;
    plane->scale_y *= size;
    plane->offset_x = plane->offset_x * size + x * (1 - size);
    plane->offset_y = plane->offset_y * size + y * (1 - size);
}

static const float ITEM_MARGIN = 128, ITEM_STEPS = 4;

static uint32_t pack_position(float at)
{
    return (uint32_t)(fminf(fmaxf((at + ITEM_MARGIN) * ITEM_STEPS, 0), 8191) + 0.5f);
}

uint32_t vr_pack_item(const VrItem* item)
{
    if (!item->in_world) return 0;
    if (!item->has_center) return 1;
    return 3 | pack_position(item->x) << 2 | pack_position(item->y) << 15;
}

static VrItem unpack_item(uint32_t word)
{
    VrItem item = {(int)(word & 1), (int)(word >> 1 & 1), 0, 0};
    item.x = (word >> 2 & 8191) / ITEM_STEPS - ITEM_MARGIN;
    item.y = (word >> 15 & 8191) / ITEM_STEPS - ITEM_MARGIN;
    return item;
}

static VrCamera received_camera;
static VrItem received_item;
static int camera_received;

void vr_receive_word(uint32_t word)
{
    static uint32_t words[VR_CAMERA_WORDS], mark;
    static int count;
    if (!mark) {
        if (word == VR_CAMERA_MARK || word == VR_ITEM_MARK) mark = word;
        count = 0;
        return;
    }
    words[count++] = word;
    if (count < (mark == VR_ITEM_MARK ? 1 : VR_CAMERA_WORDS)) return;
    if (mark == VR_ITEM_MARK) received_item = unpack_item(words[0]);
    else memcpy(&received_camera, words, sizeof received_camera);
    if (mark == VR_CAMERA_MARK) camera_received = 1;
    mark = 0;
}

const VrItem* vr_received_item(void)
{
    return &received_item;
}

int vr_received_camera(VrCamera* camera)
{
    int fresh = camera_received;
    camera_received = 0;
    if (fresh) *camera = received_camera;
    return fresh;
}

int vr_light_window(const VrView* view, float zoom_x, float zoom_y, VrWindow* window)
{
    static const float least_visible = 0.6f;
    const VrEye* eye = &view->eyes[0];
    float ahead[3], left = INFINITY, right = -INFINITY, top = INFINITY, bottom = -INFINITY;
    turn(eye->orientation, (float[3]){0, 0, -1}, ahead);
    float level = hypotf(ahead[0], ahead[2]);
    if (level < 0.2f) return 0;
    for (int i = 0; i < 4; i++) {
        float x = (i & 1 ? 1.0f : -1.0f) / zoom_x, y = (i & 2 ? 1.0f : -1.0f) / zoom_y, corner[3];
        turn_back(eye->orientation, (float[3]){(ahead[0] - ahead[2] * x) / level, y, (ahead[2] + ahead[0] * x) / level}, corner);
        if (corner[2] > -0.05f) return 0;
        float across = (corner[0] / -corner[2] - eye->left) / (eye->right - eye->left);
        float down = (eye->up - corner[1] / -corner[2]) / (eye->up - eye->down);
        left = fminf(left, across);
        right = fmaxf(right, across);
        top = fminf(top, down);
        bottom = fmaxf(bottom, down);
    }
    float whole = (right - left) * (bottom - top);
    *window = (VrWindow){fmaxf(left, 0), fminf(right, 1), fmaxf(top, 0), fminf(bottom, 1)};
    float width = window->right - window->left, height = window->bottom - window->top;
    return width > 0 && height > 0 && width * height >= least_visible * whole;
}

void vr_cull_planes(const VrView* view, const float (*camera)[4], float (*planes)[4])
{
    static const float spare_angle = 0.14f, spare_room = 0.1f, widest = 1.4f;
    float low[2] = {widest, widest}, high[2] = {-widest, -widest};
    VrPose head;
    vr_head_pose(view, &head);
    for (int i = 0; i < 8; i++) {
        const VrEye* eye = &view->eyes[i >> 2];
        float corner[3];
        turn(eye->orientation, (float[3]){i & 1 ? eye->right : eye->left, i & 2 ? eye->up : eye->down, -1}, corner);
        turn_back(head.orientation, corner, corner);
        for (int axis = 0; axis < 2; axis++) {
            float angle = atan2f(corner[axis], -corner[2]);
            low[axis] = fminf(low[axis], angle);
            high[axis] = fmaxf(high[axis], angle);
        }
    }
    for (int axis = 0; axis < 2; axis++) {
        low[axis] = fmaxf(low[axis] - spare_angle, -widest);
        high[axis] = fminf(high[axis] + spare_angle, widest);
    }
    float room = spare_room / view->world_scale;
    const float edges[6][4] = {
        {cosf(high[0]), 0, sinf(high[0]), -room},
        {-cosf(low[0]), 0, -sinf(low[0]), -room},
        {0, cosf(high[1]), sinf(high[1]), -room},
        {0, -cosf(low[1]), -sinf(low[1]), -room},
        {0, 0, -1, planes[4][3] + camera[3][2]},
        {0, 0, 1, planes[5][3] - camera[3][2] - room}};
    for (int p = 0; p < 6; p++) {
        float normal[3], reach = -INFINITY;
        turn(head.orientation, edges[p], normal);
        for (int e = 0; e < 2; e++) {
            const float* position = view->eyes[e].position;
            reach = fmaxf(reach, (normal[0] * position[0] + normal[1] * position[1] + normal[2] * position[2]) / view->world_scale);
        }
        planes[p][3] = edges[p][3] - reach;
        for (int i = 0; i < 3; i++) {
            planes[p][i] = camera[i][0] * normal[0] + camera[i][1] * normal[1] + camera[i][2] * normal[2];
            planes[p][3] += camera[3][i] * normal[i];
        }
    }
}
