#include "WM_GpuDevice.h"

#include "WM_Damage.h"
#include "WM_SpatialScene.h"
#include "WM_Virgl.h"
#include "../../../../Userland/Source/Syscalls.h"

#include <stdlib.h>
#include <string.h>

#define WM_DRM_RENDER_NODE "/dev/dri/renderD128"

#define WM_GPU_DISABLE_FILE "/var/System/wm-cpu-compositor"

#define WM_IOWR(nr, size) \
    ((3ull << 30) | ((uint64_t)(size) << 16) | ((uint64_t)'d' << 8) | (nr))

#define DRM_NR_GEM_CLOSE               0x09u
#define DRM_NR_VIRTGPU_MAP             0x41u
#define DRM_NR_VIRTGPU_EXECBUFFER      0x42u
#define DRM_NR_VIRTGPU_GETPARAM        0x43u
#define DRM_NR_VIRTGPU_RESOURCE_CREATE 0x44u
#define DRM_NR_VIRTGPU_TRANSFER_TO_HOST 0x47u
#define DRM_NR_VIRTGPU_WAIT            0x48u
#define DRM_NR_IMPLUS_SCANOUT          0x70u

#define VIRTGPU_PARAM_3D_FEATURES 1u
#define VIRTGPU_WAIT_NOWAIT       1u
#define IMPLUS_SCANOUT_SET     (1u << 0)
#define IMPLUS_SCANOUT_FLUSH   (1u << 1)
#define IMPLUS_SCANOUT_RELEASE (1u << 2)
#define WM_ERR_BUSY (-16)

typedef struct { uint32_t handle, pad; } drm_gem_close_t;
typedef struct { uint64_t offset; uint32_t handle, pad; } virtgpu_map_t;
typedef struct { uint64_t param, value; } virtgpu_getparam_t;
typedef struct {
    uint32_t target, format, bind, width, height, depth;
    uint32_t array_size, last_level, nr_samples, flags;
    uint32_t bo_handle, res_handle, size, stride;
} virtgpu_resource_create_t;
typedef struct {
    uint32_t bo_handle;
    uint32_t x, y, z, w, h, d;
    uint32_t level, offset, stride, layer_stride;
} virtgpu_transfer_t;
typedef struct { uint32_t handle, flags; } virtgpu_wait_t;
typedef struct {
    uint32_t flags, size;
    uint64_t command, bo_handles;
    uint32_t num_bo_handles;
    int32_t fence_fd;
    uint32_t ring_idx, syncobj_stride;
    uint32_t num_in_syncobjs, num_out_syncobjs;
    uint64_t in_syncobjs, out_syncobjs;
} virtgpu_execbuffer_t;
typedef struct {
    uint32_t bo_handle, flags;
    int32_t x, y;
    uint32_t width, height;
} implus_scanout_t;

_Static_assert(sizeof(virtgpu_resource_create_t) == 56u, "resource_create ABI");
_Static_assert(sizeof(virtgpu_transfer_t) == 44u, "transfer ABI");
_Static_assert(sizeof(virtgpu_execbuffer_t) == 64u, "execbuffer ABI");
_Static_assert(sizeof(implus_scanout_t) == 24u, "implus_scanout ABI");

enum {
    H_BLEND = 1, H_DSA, H_RASTERIZER, H_VS, H_FS, H_VERTEX_ELEMENTS,
    H_SAMPLER, H_FIRST_DYNAMIC
};

static const char g_vertex_shader[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: MOV OUT[1], IN[1]\n"
    "  2: END\n";

static const char g_fragment_shader[] =
    "FRAG\n"
    "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0]\n"
    "DCL SVIEW[0], 2D, FLOAT\n"
    "DCL CONST[0..1]\n"
    "DCL TEMP[0]\n"
    "  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
    "  1: MAD OUT[0], TEMP[0], CONST[0], CONST[1]\n"
    "  2: END\n";

#define WM_GPU_CMD_WORDS     (64u * 1024u)
#define WM_GPU_MAX_QUADS     (WM_MAX_WINDOWS + 8u + WM_SPATIAL_MAX_LAYERS)
#define WM_GPU_VERTEX_STRIDE 16u
#define WM_GPU_VB_BYTES      (WM_GPU_MAX_QUADS * 4u * WM_GPU_VERTEX_STRIDE)
#define WM_GPU_MAX_BOS       (WM_GPU_MAX_QUADS + 2u)

typedef struct {
    float x0, y0, x1, y1;
    float u0, v0, u1, v1;
    float c0[4];
    float c1[4];
    uint32_t view;
} gpu_quad_t;

static struct {
    int32_t fd;
    uint32_t width;
    uint32_t height;
    uint32_t next_handle;

    wm_virgl_stream_t cmd;
    uint32_t *cmd_words;

    wm_gpu_texture_t target;
    uint32_t target_surface;
    wm_gpu_texture_t vertices;
    bool scanout_lost;

    gpu_quad_t quads[WM_GPU_MAX_QUADS];
    uint32_t quad_count;
    float view_scale, view_x, view_y;
    uint32_t bos[WM_GPU_MAX_BOS];
    uint32_t bo_count;
} g = { .fd = -1 };

static int64_t gpu_ioctl(uint32_t nr, void *arg, uint32_t size)
{
    return file_ioctl(g.fd, WM_IOWR(nr, size), arg);
}

static int64_t execute(const wm_virgl_stream_t *s, const uint32_t *bos,
                       uint32_t bo_count)
{
    virtgpu_execbuffer_t exec;
    memset(&exec, 0, sizeof(exec));
    exec.size = wm_virgl_stream_bytes(s);
    exec.command = (uint64_t)(uintptr_t)s->words;
    exec.bo_handles = (uint64_t)(uintptr_t)bos;
    exec.num_bo_handles = bo_count;
    exec.fence_fd = -1;
    return gpu_ioctl(DRM_NR_VIRTGPU_EXECBUFFER, &exec, sizeof(exec));
}

bool wm_gpu_texture_wait_idle(const wm_gpu_texture_t *t)
{
    if (!t->bo) return true;
    for (uint32_t spin = 0u; spin < 100000u; ++spin) {
        virtgpu_wait_t wait = { t->bo, VIRTGPU_WAIT_NOWAIT };
        int64_t rc = gpu_ioctl(DRM_NR_VIRTGPU_WAIT, &wait, sizeof(wait));
        if (rc == 0) return true;
        if (rc != WM_ERR_BUSY) return false;
        process_yield();
    }
    return false;
}

void wm_gpu_texture_release(wm_gpu_texture_t *t)
{
    if (!t->bo) {
        memset(t, 0, sizeof(*t));
        return;
    }

    if (t->view && g.fd >= 0) {
        uint32_t words[4];
        wm_virgl_stream_t s;
        wm_virgl_stream_init(&s, words, 4u);
        wm_virgl_destroy_object(&s, WM_VIRGL_OBJECT_SAMPLER_VIEW, t->view);
        (void)execute(&s, NULL, 0u);
    }
    (void)wm_gpu_texture_wait_idle(t);
    if (t->pixels) (void)os_munmap(t->pixels, t->bytes);
    drm_gem_close_t close_args = { t->bo, 0u };
    (void)gpu_ioctl(DRM_NR_GEM_CLOSE, &close_args, sizeof(close_args));
    memset(t, 0, sizeof(*t));
}

static bool resource_create(wm_gpu_texture_t *t, uint32_t target,
                            uint32_t format, uint32_t bind,
                            uint32_t width, uint32_t height,
                            uint32_t backing_bytes, bool map)
{
    memset(t, 0, sizeof(*t));
    virtgpu_resource_create_t create;
    memset(&create, 0, sizeof(create));
    create.target = target;
    create.format = format;
    create.bind = bind;
    create.width = width;
    create.height = height;
    create.depth = 1u;
    create.array_size = 1u;
    create.size = backing_bytes;
    create.stride = target == WM_VIRGL_TARGET_BUFFER ? 0u : width * 4u;
    int64_t rc = gpu_ioctl(DRM_NR_VIRTGPU_RESOURCE_CREATE, &create,
                           sizeof(create));
    if (rc < 0 || create.bo_handle == 0u) {
        return false;
    }
    t->bo = create.bo_handle;
    t->resource = create.res_handle;
    t->width = width;
    t->height = height;
    t->bytes = create.size;
    if (!map) return true;

    virtgpu_map_t m = { 0u, t->bo, 0u };
    rc = gpu_ioctl(DRM_NR_VIRTGPU_MAP, &m, sizeof(m));
    if (rc < 0) {
        wm_gpu_texture_release(t);
        return false;
    }
    t->pixels = (uint32_t *)file_dev_mmap(g.fd, m.offset, t->bytes);
    if (!t->pixels) {
        wm_gpu_texture_release(t);
        return false;
    }
    return true;
}

bool wm_gpu_texture_create(wm_gpu_texture_t *t, uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u ||
        width > WM_GPU_TEX_MAX || height > WM_GPU_TEX_MAX) return false;
    if (!resource_create(t, WM_VIRGL_TARGET_TEXTURE_2D,
                         WM_VIRGL_FORMAT_B8G8R8A8_UNORM,
                         WM_VIRGL_BIND_SAMPLER_VIEW, width, height,
                         width * height * 4u, true)) return false;
    uint32_t words[16];
    wm_virgl_stream_t s;
    wm_virgl_stream_init(&s, words, 16u);
    uint32_t view = g.next_handle++;
    wm_virgl_create_sampler_view_2d(&s, view, t->resource,
                                    WM_VIRGL_FORMAT_B8G8R8A8_UNORM);
    if (s.overflow || execute(&s, &t->bo, 1u) < 0) {
        wm_gpu_texture_release(t);
        return false;
    }
    t->view = view;
    return true;
}

bool wm_gpu_texture_upload(const wm_gpu_texture_t *t, wm_rect_t r)
{
    r = wm_rect_intersection(r, (wm_rect_t){0, 0, t->width, t->height});
    if (r.w == 0u || r.h == 0u) return true;
    virtgpu_transfer_t tr;
    memset(&tr, 0, sizeof(tr));
    tr.bo_handle = t->bo;
    tr.x = (uint32_t)r.x;
    tr.y = (uint32_t)r.y;
    tr.w = r.w;
    tr.h = r.h;
    tr.d = 1u;
    tr.stride = t->width * 4u;
    tr.offset = ((uint32_t)r.y * t->width + (uint32_t)r.x) * 4u;
    int64_t rc = gpu_ioctl(DRM_NR_VIRTGPU_TRANSFER_TO_HOST, &tr, sizeof(tr));
    if (rc < 0) {
        return false;
    }
    return true;
}

void wm_gpu_texture_clear(const wm_gpu_texture_t *t, wm_rect_t r)
{
    r = wm_rect_intersection(r, (wm_rect_t){0, 0, t->width, t->height});
    for (uint32_t row = 0u; row < r.h; ++row)
        memset(&t->pixels[((uint32_t)r.y + row) * t->width + (uint32_t)r.x],
               0, (size_t)r.w * sizeof(uint32_t));
}

static bool submit(void)
{
    if (g.cmd.overflow) return false;
    if (g.cmd.length == 0u) return true;
    int64_t rc = execute(&g.cmd, g.bos, g.bo_count);
    wm_virgl_stream_reset(&g.cmd);
    return rc >= 0;
}

static int64_t scanout(uint32_t flags, wm_rect_t r)
{
    implus_scanout_t so;
    memset(&so, 0, sizeof(so));
    so.bo_handle = g.target.bo;
    so.flags = flags;
    if (flags & IMPLUS_SCANOUT_SET) {
        so.width = g.width;
        so.height = g.height;
    } else {
        so.x = r.x;
        so.y = r.y;
        so.width = r.w;
        so.height = r.h;
    }
    return gpu_ioctl(DRM_NR_IMPLUS_SCANOUT, &so, sizeof(so));
}

static void release_target(void)
{
    if (g.target_surface) {
        wm_virgl_stream_reset(&g.cmd);
        wm_virgl_destroy_object(&g.cmd, WM_VIRGL_OBJECT_SURFACE,
                                g.target_surface);
        g.bo_count = 0u;
        (void)submit();
        g.target_surface = 0u;
    }
    wm_gpu_texture_release(&g.target);
}

static bool create_target(uint32_t width, uint32_t height)
{
    g.width = width;
    g.height = height;
    if (!resource_create(&g.target, WM_VIRGL_TARGET_TEXTURE_2D,
                         WM_VIRGL_FORMAT_B8G8R8A8_UNORM,
                         WM_VIRGL_BIND_RENDER_TARGET |
                         WM_VIRGL_BIND_SAMPLER_VIEW |
                         WM_VIRGL_BIND_SCANOUT,
                         width, height, 4096u, false)) return false;
    g.target_surface = g.next_handle++;
    wm_virgl_create_surface(&g.cmd, g.target_surface, g.target.resource,
                            WM_VIRGL_FORMAT_B8G8R8A8_UNORM);
    g.bos[0] = g.target.bo;
    g.bos[1] = g.vertices.bo;
    g.bo_count = 2u;
    return submit();
}

void wm_gpu_device_close(void)
{
    if (g.fd >= 0) {
        if (g.target.bo)
            (void)scanout(IMPLUS_SCANOUT_RELEASE, (wm_rect_t){0, 0, 0u, 0u});
        release_target();
        wm_gpu_texture_release(&g.vertices);
        (void)file_close(g.fd);
    }
    free(g.cmd_words);
    memset(&g, 0, sizeof(g));
    g.fd = -1;
}

bool wm_gpu_device_is_open(void)
{
    return g.fd >= 0;
}

bool wm_gpu_device_open(uint32_t width, uint32_t height)
{
    if (g.fd >= 0) return false;
    if (width == 0u || height == 0u ||
        width > WM_GPU_TEX_MAX || height > WM_GPU_TEX_MAX) return false;

    file_stat_t st;
    memset(&st, 0, sizeof(st));
    if (file_stat(WM_GPU_DISABLE_FILE, &st) >= 0 && st.exists) {
        return false;
    }

    g.fd = file_open(WM_DRM_RENDER_NODE, 2u);
    if (g.fd < 0) {
        g.fd = -1;
        return false;
    }
    uint32_t has_3d = 0u;
    virtgpu_getparam_t param = { VIRTGPU_PARAM_3D_FEATURES,
                                 (uint64_t)(uintptr_t)&has_3d };
    if (gpu_ioctl(DRM_NR_VIRTGPU_GETPARAM, &param, sizeof(param)) < 0 ||
        has_3d == 0u) {
        wm_gpu_device_close();
        return false;
    }

    g.cmd_words = (uint32_t *)malloc(WM_GPU_CMD_WORDS * sizeof(uint32_t));
    if (!g.cmd_words) {
        wm_gpu_device_close();
        return false;
    }
    wm_virgl_stream_init(&g.cmd, g.cmd_words, WM_GPU_CMD_WORDS);
    g.next_handle = H_FIRST_DYNAMIC;

    wm_virgl_create_sub_ctx(&g.cmd, 1u);
    wm_virgl_set_sub_ctx(&g.cmd, 1u);
    wm_virgl_create_blend_premultiplied(&g.cmd, H_BLEND);
    wm_virgl_create_dsa_disabled(&g.cmd, H_DSA);
    wm_virgl_create_rasterizer(&g.cmd, H_RASTERIZER);
    wm_virgl_create_shader(&g.cmd, H_VS, WM_VIRGL_SHADER_VERTEX,
                           g_vertex_shader);
    wm_virgl_create_shader(&g.cmd, H_FS, WM_VIRGL_SHADER_FRAGMENT,
                           g_fragment_shader);
    wm_virgl_create_vertex_elements_pos_tex(&g.cmd, H_VERTEX_ELEMENTS);
    wm_virgl_create_sampler_state(&g.cmd, H_SAMPLER, true);

    if (!resource_create(&g.vertices, WM_VIRGL_TARGET_BUFFER,
                         WM_VIRGL_FORMAT_R8_UNORM,
                         WM_VIRGL_BIND_VERTEX_BUFFER, WM_GPU_VB_BYTES, 1u,
                         WM_GPU_VB_BYTES, false) ||
        !create_target(width, height)) {
        wm_gpu_device_close();
        return false;
    }
    return true;
}

bool wm_gpu_device_resize(uint32_t width, uint32_t height)
{
    if (g.fd < 0) return false;
    (void)scanout(IMPLUS_SCANOUT_RELEASE, (wm_rect_t){0, 0, 0u, 0u});
    release_target();
    wm_virgl_stream_reset(&g.cmd);
    g.scanout_lost = false;
    return width != 0u && height != 0u &&
           width <= WM_GPU_TEX_MAX && height <= WM_GPU_TEX_MAX &&
           create_target(width, height);
}

bool wm_gpu_device_scanout(void)
{
    return scanout(IMPLUS_SCANOUT_SET, (wm_rect_t){0, 0, 0u, 0u}) >= 0;
}

void wm_gpu_device_leave_screen(void)
{
    (void)scanout(IMPLUS_SCANOUT_RELEASE, (wm_rect_t){0, 0, 0u, 0u});
    g.scanout_lost = true;
}

bool wm_gpu_device_scanout_lost(void)
{
    return g.scanout_lost;
}

bool wm_gpu_device_present(wm_rect_t r)
{
    int64_t rc = scanout(IMPLUS_SCANOUT_FLUSH, r);
    if (rc >= 0 && !g.scanout_lost) return true;

    if (scanout(IMPLUS_SCANOUT_SET, (wm_rect_t){0, 0, 0u, 0u}) >= 0) {
        g.scanout_lost = false;
        return scanout(IMPLUS_SCANOUT_FLUSH,
                       (wm_rect_t){0, 0, g.width, g.height}) >= 0;
    }
    g.scanout_lost = true;
    return true;
}

void wm_gpu_frame_begin(void)
{
    wm_virgl_stream_reset(&g.cmd);
    g.quad_count = 0u;
    g.bos[0] = g.target.bo;
    g.bos[1] = g.vertices.bo;
    g.bo_count = 2u;
    wm_gpu_frame_view(1.0f, 0.0f, 0.0f);
}

void wm_gpu_frame_view(float scale, float center_x, float center_y)
{
    g.view_scale = scale;
    g.view_x = center_x * (1.0f - scale);
    g.view_y = center_y * (1.0f - scale);
}

void wm_gpu_frame_quad(const wm_gpu_texture_t *t, float x0, float y0,
                       float x1, float y1, uint32_t tex_w, uint32_t tex_h,
                       float alpha, bool force_opaque)
{
    if (g.quad_count >= WM_GPU_MAX_QUADS || !t->view) return;
    gpu_quad_t *q = &g.quads[g.quad_count++];
    q->x0 = x0 * g.view_scale + g.view_x;
    q->y0 = y0 * g.view_scale + g.view_y;
    q->x1 = x1 * g.view_scale + g.view_x;
    q->y1 = y1 * g.view_scale + g.view_y;
    q->u0 = 0.0f;
    q->v0 = 0.0f;
    q->u1 = (float)tex_w / (float)t->width;
    q->v1 = (float)tex_h / (float)t->height;
    if (force_opaque) {
        q->c0[0] = q->c0[1] = q->c0[2] = alpha; q->c0[3] = 0.0f;
        q->c1[0] = q->c1[1] = q->c1[2] = 0.0f;  q->c1[3] = alpha;
    } else {
        q->c0[0] = q->c0[1] = q->c0[2] = q->c0[3] = alpha;
        q->c1[0] = q->c1[1] = q->c1[2] = q->c1[3] = 0.0f;
    }
    q->view = t->view;
    g.bos[g.bo_count++] = t->bo;
}

static void encode_frame(void)
{
    float vertices[WM_GPU_MAX_QUADS * 16u];
    float sx = 2.0f / (float)g.width;
    float sy = 2.0f / (float)g.height;
    for (uint32_t i = 0u; i < g.quad_count; ++i) {
        const gpu_quad_t *q = &g.quads[i];

        float l = q->x0 * sx - 1.0f, r = q->x1 * sx - 1.0f;
        float t = q->y0 * sy - 1.0f, b = q->y1 * sy - 1.0f;
        float *v = &vertices[i * 16u];
        v[0]  = l; v[1]  = t; v[2]  = q->u0; v[3]  = q->v0;
        v[4]  = l; v[5]  = b; v[6]  = q->u0; v[7]  = q->v1;
        v[8]  = r; v[9]  = t; v[10] = q->u1; v[11] = q->v0;
        v[12] = r; v[13] = b; v[14] = q->u1; v[15] = q->v1;
    }

    wm_virgl_stream_t *s = &g.cmd;
    wm_virgl_set_framebuffer(s, g.target_surface);
    wm_virgl_set_viewport(s, g.width, g.height);
    wm_virgl_bind_object(s, WM_VIRGL_OBJECT_BLEND, H_BLEND);
    wm_virgl_bind_object(s, WM_VIRGL_OBJECT_DSA, H_DSA);
    wm_virgl_bind_object(s, WM_VIRGL_OBJECT_RASTERIZER, H_RASTERIZER);
    wm_virgl_bind_object(s, WM_VIRGL_OBJECT_VERTEX_ELEMENTS,
                         H_VERTEX_ELEMENTS);
    wm_virgl_bind_shader(s, H_VS, WM_VIRGL_SHADER_VERTEX);
    wm_virgl_bind_shader(s, H_FS, WM_VIRGL_SHADER_FRAGMENT);
    wm_virgl_bind_sampler_state(s, WM_VIRGL_SHADER_FRAGMENT, H_SAMPLER);
    if (g.quad_count != 0u)
        wm_virgl_inline_write_buffer(s, g.vertices.resource, 0u, vertices,
                                     g.quad_count * 4u * WM_GPU_VERTEX_STRIDE);
    wm_virgl_set_vertex_buffer(s, WM_GPU_VERTEX_STRIDE, 0u,
                               g.vertices.resource);
    for (uint32_t i = 0u; i < g.quad_count; ++i) {
        const gpu_quad_t *q = &g.quads[i];
        float constants[8] = {
            q->c0[0], q->c0[1], q->c0[2], q->c0[3],
            q->c1[0], q->c1[1], q->c1[2], q->c1[3]
        };
        wm_virgl_set_constants(s, WM_VIRGL_SHADER_FRAGMENT, constants, 8u);
        wm_virgl_set_sampler_view(s, WM_VIRGL_SHADER_FRAGMENT, q->view);
        wm_virgl_draw_arrays(s, WM_VIRGL_PRIM_TRIANGLE_STRIP, i * 4u, 4u);
    }
}

bool wm_gpu_frame_submit(void)
{
    encode_frame();
    return submit();
}
