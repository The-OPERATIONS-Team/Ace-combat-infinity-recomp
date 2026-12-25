static VrProjection vr_camera = {0, 0, 1.634f, 2.904f};
static VrView vr_head_view, vr_hud_view;
static float vr_widen = 1;
static int vr_view_ready, vr_scene_draws;
static int vr_upload_valid;

static VrPose vr_hud_pose(const VrPose* camera)
{
    enum { PAUSED = 30 };
    static VrPose seen, pose;
    static int still;
    still = memcmp(camera, &seen, sizeof seen) ? 0 : still + (still < PAUSED);
    seen = *camera;
    if (still < PAUSED) vr_head_pose(&vr_head_view, &pose);
    return pose;
}

static void vr_begin_frame(void)
{
    static int zoomed;
    VrCamera camera;
    if (vr_view_ready) return;
    vr_view_ready = 1;
    int follows = vr_received_camera(&camera);
    float zoom_x = vr_camera.zoom_x * vr_widen, zoom_y = vr_camera.zoom_y * vr_widen;
    vr_widen = follows ? camera.widen : 1;
    xr_view(&vr_head_view);
    zoomed = !follows && vr_is_zoomed(zoom_x, zoomed);
    if (!vr_scene_draws || zoomed) vr_head_view.immersive = 0;
    vr_scene_draws = 0;
    if (vr_head_view.immersive) {
        float size = settings_get(SETTING_VR_HUD_SIZE) / 1000.0f;
        vr_head_view.hud_tan_x = size / zoom_x;
        vr_head_view.hud_tan_y = size / zoom_y;
    }
    xr_share_view(&vr_head_view);
    g_vr_view = vr_hud_view = vr_head_view;
    if (!follows) return;
    VrPose hud = vr_hud_pose(&camera.head);
    vr_see_from(&g_vr_view, &camera.head);
    vr_see_from(&vr_hud_view, &hud);
}

static uint32_t vr_sampled_units(void)
{
    uint32_t units = 0;
    if (!fetch_fp()) return 0;
    for (uint32_t at = 0; at + 4 <= g_fp_nwords;) {
        FpInstr in;
        at += 4 * (uint32_t)fp_decode_instr(&g_fp_words[at], &in);
        if (in.opcode == FP_TEX || in.opcode == FP_TXP || in.opcode == FP_TXD || in.opcode == FP_TXL || in.opcode == FP_TXB)
            units |= 1u << (in.tex_unit & 15);
        if (in.end) break;
    }
    return units;
}

static int vr_measures_light(const Surf* rt)
{
    if (!rt->isf || rt->w < 8 || rt->w > 256 || rt->h > 256) return 0;
    uint32_t units = vr_sampled_units();
    for (int unit = 0; unit < 16; unit++) {
        const RsxTexture* texture = &g_rsx.tex[unit];
        if (!(units >> unit & 1) || !(texture->control0 >> 31)) continue;
        uint32_t ea = resolve(texture->offset, (texture->format & 3) - 1);
        for (int at = g_surfhead[surf_hkey(ea)]; at; at = g_surf[at - 1].hnext) {
            const Surf* s = &g_surf[at - 1];
            if (s->ea == ea && s->inited && s->layers > 1 && s->w == texture->image_rect >> 16 &&
                s->h == (texture->image_rect & 0xffff)) return 1;
        }
    }
    return 0;
}

static void vr_plan_light(VrPlan* plan, const Surf* rt)
{
    if (!g_vr_view.immersive || !vr_measures_light(rt)) return;
    int visible = vr_light_window(&vr_head_view, vr_camera.zoom_x * vr_widen, vr_camera.zoom_y * vr_widen, &plan->light);
    plan->measures_light = visible;
    plan->keeps_light = !visible && rt->inited;
}

static int vr_shows_guest_picture(void)
{
    uint32_t units = vr_sampled_units();
    for (int unit = 0; unit < 16; unit++) {
        const RsxTexture* texture = &g_rsx.tex[unit];
        if (!(units >> unit & 1) || !(texture->control0 >> 31)) continue;
        uint32_t ea = resolve(texture->offset, (texture->format & 3) - 1);
        for (int at = g_surfhead[surf_hkey(ea)]; at; at = g_surf[at - 1].hnext)
            if (g_surf[at - 1].ea == ea && g_surf[at - 1].inited && g_surf[at - 1].layers > 1) return 0;
    }
    return units != 0;
}

static int vr_covers_surface(const Geo* geo)
{
    float vertices[8][16][4];
    if (geo->nuniq > 8) return 0;
    for (uint32_t v = 0; v < geo->nuniq; v++)
        for (uint32_t a = 0; a < 16; a++) staged_vertex(a, geo_vertex(geo, v), vertices[v][a]);
    return vr_fills_screen((const uint32_t(*)[4])g_rsx.vp_instr, g_rsx.vp_start & 0x1ff,
                           (const float(*)[4])g_rsx.vp_const, (const float(*)[16][4])vertices, (int)geo->nuniq);
}

static float vr_limit(float value, int open)
{
    static const float beyond = 1e4f;
    if (open && fabsf(value) >= 0.999f) return copysignf(beyond, value);
    return fminf(fmaxf(value, -1.0f), 1.0f);
}

static void vr_place(VrPlane* plane, const Surf* rt, int open)
{
    float half_w = rt->w * 0.5f, half_h = rt->h * 0.5f;
    float sx = g_rsx.vp_scale[0], sy = g_rsx.vp_scale[1], ox = g_rsx.vp_offset[0], oy = g_rsx.vp_offset[1];
    if (sx == 0 || sy == 0) sx = ox = half_w, sy = oy = half_h;
    plane->scale_x = sx / half_w;
    plane->scale_y = fabsf(sy) / half_h;
    plane->offset_x = (ox - half_w) / half_w;
    plane->offset_y = (oy - half_h) / (sy < 0 ? -half_h : half_h);

    float x = (float)(g_rsx.scissor_h & 0xffff), w = (float)(g_rsx.scissor_h >> 16);
    float y = (float)(g_rsx.scissor_v & 0xffff), h = (float)(g_rsx.scissor_v >> 16);
    if (w == 0 || h == 0) x = y = 0, w = rt->w, h = rt->h;
    float x0 = vr_limit((x - ox) / sx, open), x1 = vr_limit((x + w - ox) / sx, open);
    float y0 = vr_limit((y - oy) / sy, open), y1 = vr_limit((y + h - oy) / sy, open);
    plane->left = fminf(x0, x1);
    plane->right = fmaxf(x0, x1);
    plane->bottom = fminf(y0, y1);
    plane->top = fmaxf(y0, y1);
    plane->zoom_x = vr_camera.zoom_x;
    plane->zoom_y = vr_camera.zoom_y;
}

static void vr_plan_draw(VrPlan* plan, const Surf* rt, const Geo* geo)
{
    memset(plan, 0, sizeof *plan);
    if (rt->layers < 2) {
        vr_plan_light(plan, rt);
        return;
    }
    vr_begin_frame();
    int interface_layer = rsx_is_display_size(rt->w, rt->h);
    vr_find_matrices(vp_program_hash(NULL), (const uint32_t(*)[4])g_rsx.vp_instr, g_rsx.vp_start & 0x1ff,
                     (const float(*)[4])g_rsx.vp_const, &plan->matrices);
    plan->kind = VR_SCENE;
    plan->up = g_rsx.vp_scale[1] > 0 ? -1.0f : 1.0f;
    const VrItem* item = vr_received_item();
    int on_target = interface_layer && item->in_world && g_vr_view.immersive;
    vr_place(&plan->plane, rt, !interface_layer || on_target);
    plan->plane.placement = interface_layer && !on_target ? VR_AT_HUD : VR_AT_INFINITY;
    if (on_target) vr_shrink_plane(&plan->plane, item, vr_hud_view.hud_tan_x * vr_camera.zoom_x, plan->up);
    if (plan->matrices.feeds_position) {
        if (plan->plane.scale_x > 0.95f && plan->plane.scale_y > 0.95f) {
            for (int i = 0; i < plan->matrices.count; i++)
                if (plan->matrices.projection[i].depth_slope < 0 && rt->w >= 512) {
                    vr_camera = plan->matrices.projection[i];
                    vr_scene_draws++;
                }
            return;
        }
        plan->matrices.count = 0;
    } else if (vr_covers_surface(geo)) {
        if (!interface_layer || !vr_shows_guest_picture()) return;
        if (g_rsx.blend_enable) plan->plane.placement = VR_OVER_VIEW;
    }
    plan->kind = VR_PLANE;
}

static void vr_aim_light(const VrPlan* plan, const Surf* rt, VkViewport* viewport)
{
    if (!plan->measures_light) return;
    float width = plan->light.right - plan->light.left, height = plan->light.bottom - plan->light.top;
    viewport->x = (viewport->x - plan->light.left * rt->w) / width;
    viewport->y = (viewport->y - plan->light.top * rt->h) / height;
    viewport->width /= width;
    viewport->height /= height;
}

static uint32_t vr_upload(const VrPlan* plan)
{
    static VrDraw last;
    static uint32_t offset;
    VrDraw draw;
    if (plan->kind == VR_MONO) return 0;
    memset(&draw, 0, sizeof draw);
    const VrView* view = plan->kind == VR_PLANE && plan->plane.placement == VR_AT_HUD ? &vr_hud_view : &g_vr_view;
    float zoom = view == &vr_hud_view ? 1.0f / view->hud_tan_y
               : plan->matrices.count ? plan->matrices.projection[0].zoom_y : vr_camera.zoom_y;
    draw.point[0] = vr_point_scale(&g_vr_view, zoom);
    vr_eye_matrices(&draw, &g_vr_view, &plan->matrices, (const float(*)[4])g_rsx.vp_const, plan->up);
    if (plan->kind == VR_PLANE) vr_eye_planes(&draw, view, &plan->plane, plan->up);
    if (vr_upload_valid && !memcmp(&draw, &last, sizeof draw)) return offset;
    last = draw;
    offset = g_uoff;
    memcpy(g_uptr + g_uoff, &draw, sizeof draw);
    g_uoff += ((uint32_t)sizeof draw + g_ubo_align - 1) & ~(g_ubo_align - 1);
    vr_upload_valid = 1;
    return offset;
}

static VkRect2D vr_window_part(const Surf* s)
{
    VkRect2D part = {{0, 0}, {s->gpu_w, s->gpu_h}};
    const VrEye* eye = &g_vr_view.eyes[0];
    if (!g_vr_view.immersive || s->layers < 2) return part;
    float across = eye->right - eye->left, down = eye->up - eye->down;
    float width = fminf(across, down * 16 / 9), height = width * 9 / 16;
    float left = fminf(fmaxf(-width / 2, eye->left), eye->right - width);
    float top = fmaxf(fminf(height / 2, eye->up), eye->down + height);
    part.offset.x = (int32_t)((left - eye->left) / across * s->gpu_w);
    part.offset.y = (int32_t)((eye->up - top) / down * s->gpu_h);
    part.extent.width = min_u32((uint32_t)(width / across * s->gpu_w + 0.5f), s->gpu_w - (uint32_t)part.offset.x);
    part.extent.height = min_u32((uint32_t)(height / down * s->gpu_h + 0.5f), s->gpu_h - (uint32_t)part.offset.y);
    return part;
}

static void vr_present(const Surf* s)
{
    vr_begin_frame();
    rsxvk_present_image(s->img, vr_window_part(s), 16, 9);
    VrView view = g_vr_view;
    if (s->layers < 2) view.immersive = 0;
    xr_show(s->img, s->gpu_w, s->gpu_h, s->layers, &view);
    vr_view_ready = 0;
}
