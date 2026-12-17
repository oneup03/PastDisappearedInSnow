/* The GPU's side of picture.h: each frame's rectangles go into a 256x224 picture in video memory,
 * and that goes on a screen. */
#include "video.h"

#include <3ds.h>
#include <citro3d.h>
#include <string.h>

#include "picture.h"
#include "picture_shbin.h"

enum {
    SCREEN_HEIGHT = 240,
    TOP_WIDTH = 400,
    BOTTOM_WIDTH = 320,
    TARGET_SIZE = 256,
    SCREEN_RECTS = 1,  /* after the picture's own */
    STENCIL_SPRITE = 1,
    NO_DEPTH = -1,
};

static DVLB_s *g_shader_file;
static shaderProgram_s g_shader;
static int g_projection;
static C3D_AttrInfo g_attributes;

static Picture g_pic;
static C3D_Tex g_textures[PIC_TEX_COUNT];
static uint16 *g_indices;

static C3D_Tex g_target_texture;  /* the picture, drawn by the GPU */
static C3D_RenderTarget *g_target;
static C3D_Tex g_cpu_texture;     /* or by PictureDraw */
static uint32 *g_cpu_pixels;
static C3D_RenderTarget *g_screens[2];
static C3D_Mtx g_to_picture, g_to_screen[2];
static VideoTimes g_times;

static double Milliseconds(u64 ticks) { return (double)ticks * 1000 / SYSCLOCK_ARM11; }

static bool MakeTexture(C3D_Tex *texture, GPU_TEXCOLOR format) {
    if (!C3D_TexInit(texture, TARGET_SIZE, TARGET_SIZE, format))
        return false;
    C3D_TexSetFilter(texture, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(texture, GPU_REPEAT, GPU_REPEAT);
    memset(texture->data, 0, texture->size);
    C3D_TexFlush(texture);
    return true;
}

bool VideoInit(void) {
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE))
        return false;
    g_shader_file = DVLB_ParseFile((u32 *)(uintptr_t)picture_shbin, picture_shbin_size);
    shaderProgramInit(&g_shader);
    shaderProgramSetVsh(&g_shader, &g_shader_file->DVLE[0]);
    g_projection = shaderInstanceGetUniformLocation(g_shader.vertexShader, "projection");
    AttrInfo_Init(&g_attributes);
    AttrInfo_AddLoader(&g_attributes, 0, GPU_SHORT, 4);
    AttrInfo_AddLoader(&g_attributes, 1, GPU_SHORT, 4);
    AttrInfo_AddLoader(&g_attributes, 2, GPU_UNSIGNED_BYTE, 4);

    for (int i = 0; i < PIC_TEX_COUNT; i++) {
        if (!MakeTexture(&g_textures[i], GPU_RGBA5551))
            return false;
        g_pic.textures[i] = (uint16 *)g_textures[i].data;
    }
    const int rects = PIC_MAX_RECTS + SCREEN_RECTS;
    g_pic.vertices = (PicVertex *)linearAlloc((size_t)rects * 4 * sizeof(PicVertex));
    g_indices = (uint16 *)linearAlloc((size_t)rects * 6 * sizeof(uint16));
    g_cpu_pixels = (uint32 *)linearAlloc(TARGET_SIZE * TARGET_SIZE * 4);
    if (!g_pic.vertices || !g_indices || !g_cpu_pixels || !MakeTexture(&g_cpu_texture, GPU_RGBA8) ||
        !C3D_TexInitVRAM(&g_target_texture, TARGET_SIZE, TARGET_SIZE, GPU_RGBA8))
        return false;
    for (int i = 0; i < rects; i++) {
        static const uint8 kCorners[6] = {0, 2, 1, 1, 2, 3};
        for (int c = 0; c < 6; c++)
            g_indices[i * 6 + c] = (uint16)(i * 4 + kCorners[c]);
    }
    GSPGPU_FlushDataCache(g_indices, (u32)rects * 6 * sizeof(uint16));
    memset(g_cpu_pixels, 0, TARGET_SIZE * TARGET_SIZE * 4);

    g_target = C3D_RenderTargetCreateFromTex(&g_target_texture, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24_STENCIL8);
    g_screens[VIDEO_TOP] = C3D_RenderTargetCreate(SCREEN_HEIGHT, TOP_WIDTH, GPU_RB_RGB8, NO_DEPTH);
    g_screens[VIDEO_BOTTOM] = C3D_RenderTargetCreate(SCREEN_HEIGHT, BOTTOM_WIDTH, GPU_RB_RGB8, NO_DEPTH);
    if (!g_target || !g_screens[VIDEO_TOP] || !g_screens[VIDEO_BOTTOM])
        return false;
    const u32 transfer = GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8);
    C3D_RenderTargetSetOutput(g_screens[VIDEO_TOP], GFX_TOP, GFX_LEFT, transfer);
    C3D_RenderTargetSetOutput(g_screens[VIDEO_BOTTOM], GFX_BOTTOM, GFX_LEFT, transfer);
    Mtx_Ortho(&g_to_picture, 0, TARGET_SIZE, TARGET_SIZE, 0, 0, 1, true);
    Mtx_OrthoTilt(&g_to_screen[VIDEO_TOP], 0, TOP_WIDTH, SCREEN_HEIGHT, 0, 0, 1, true);
    Mtx_OrthoTilt(&g_to_screen[VIDEO_BOTTOM], 0, BOTTOM_WIDTH, SCREEN_HEIGHT, 0, 0, 1, true);
    return true;
}

void VideoExit(void) {
    C3D_Fini();
    shaderProgramFree(&g_shader);
    DVLB_Free(g_shader_file);
}

/* ---- how pixels are mixed --------------------------------------------------------- */

/* One step of the mixing: rgb from a and b (and c to blend them by), alpha from alpha_from. */
static void Step(int stage, GPU_COMBINEFUNC how, GPU_TEVSRC a, GPU_TEVSRC b, GPU_TEVSRC c, bool b_alpha, bool c_alpha,
                 GPU_TEVSRC alpha_from) {
    C3D_TexEnv *env = C3D_GetTexEnv(stage);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, a, b, c);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, b_alpha ? GPU_TEVOP_RGB_SRC_ALPHA : GPU_TEVOP_RGB_SRC_COLOR,
                    c_alpha ? GPU_TEVOP_RGB_SRC_ALPHA : GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvFunc(env, C3D_RGB, how);
    C3D_TexEnvSrc(env, C3D_Alpha, alpha_from, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
}

/* As picture.h says: min(base + add, 1) * brightness. */
static void Mixing(int flags) {
    const GPU_TEVSRC base = flags & PIC_BACKDROP ? GPU_CONSTANT : GPU_TEXTURE0;
    const u32 backdrop = g_pic.backdrop[0] | (u32)g_pic.backdrop[1] << 8 | (u32)g_pic.backdrop[2] << 16 | 0xFF000000;
    int stage = 0;
    if (flags & PIC_ADD_BG3) {
        Step(stage, GPU_INTERPOLATE, GPU_TEXTURE1, GPU_PRIMARY_COLOR, GPU_TEXTURE1, false, true, base);
        C3D_TexEnvColor(C3D_GetTexEnv(stage++), backdrop);
        Step(stage, GPU_ADD, base, GPU_PREVIOUS, GPU_PREVIOUS, false, false, GPU_PREVIOUS);
    } else {
        Step(stage, GPU_ADD, base, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, false, false, base);
    }
    C3D_TexEnvColor(C3D_GetTexEnv(stage++), backdrop);
    Step(stage++, GPU_MODULATE, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, true, false, GPU_PREVIOUS);
    while (stage < 6)
        C3D_TexEnvInit(C3D_GetTexEnv(stage++));
}

/* ---- a frame ------------------------------------------------------------------------ */

static void DrawRects(int first, int count) {
    C3D_DrawElements(GPU_TRIANGLES, count * 6, C3D_UNSIGNED_SHORT, g_indices + first * 6);
}

static void DrawPicture(void) {
    C3D_RenderTargetClear(g_target, C3D_CLEAR_ALL, 0x000000FF, 0);
    C3D_FrameDrawOn(g_target);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_projection, &g_to_picture);
    C3D_AlphaTest(true, GPU_GREATER, 0);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    C3D_TexBind(1, &g_textures[PIC_TEX_BG3_BOTH]);  /* (it can't be unbound again) */
    for (int i = 0; i < g_pic.draw_count; i++) {
        const PicDraw *draw = &g_pic.draws[i];
        Mixing(draw->flags);
        C3D_TexBind(0, &g_textures[draw->texture]);
        if (draw->flags & PIC_SPRITES) {
            C3D_StencilTest(true, GPU_NOTEQUAL, STENCIL_SPRITE, 0xFF, 0xFF);
            C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE);
        } else {
            C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
        }
        DrawRects(draw->first, draw->count);
    }
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
}

static void DrawScreen(VideoScreen screen, VideoSize size, C3D_Tex *picture) {
    const int wide = screen == VIDEO_TOP ? TOP_WIDTH : BOTTOM_WIDTH;
    int width = PIC_WIDTH, height = PIC_HEIGHT;
    if (size != VIDEO_EXACT) {
        height = SCREEN_HEIGHT;
        /* The console's pixels are 8:7, so 256x224 of them are 293x224 square ones. */
        width = size == VIDEO_FIT ? 313 : wide;
    }
    const int left = (wide - width) / 2, top = (SCREEN_HEIGHT - height) / 2;
    PicVertex *to = g_pic.vertices + PIC_MAX_RECTS * 4;
    for (int corner = 0; corner < 4; corner++) {
        int right = corner & 1, down = corner >> 1;
        to[corner] = (PicVertex){
            .x = (int16)(left + right * width), .y = (int16)(top + down * height),
            .u0 = (int16)(right * PIC_WIDTH), .v0 = (int16)(down * PIC_HEIGHT),
            .r = 255, .g = 255, .b = 255, .a = 255,
        };
    }
    GSPGPU_FlushDataCache(to, 4 * sizeof(PicVertex));
    GPU_TEXTURE_FILTER_PARAM filter = size == VIDEO_EXACT ? GPU_NEAREST : GPU_LINEAR;
    C3D_TexSetFilter(picture, filter, filter);
    C3D_TexSetWrap(picture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    C3D_RenderTargetClear(g_screens[screen], C3D_CLEAR_COLOR, 0, 0);  /* 24 bits, with no alpha */
    C3D_FrameDrawOn(g_screens[screen]);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_projection, &g_to_screen[screen]);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    Step(0, GPU_REPLACE, GPU_TEXTURE0, GPU_TEXTURE0, GPU_TEXTURE0, false, false, GPU_TEXTURE0);
    for (int stage = 1; stage < 6; stage++)
        C3D_TexEnvInit(C3D_GetTexEnv(stage));
    C3D_TexBind(0, picture);
    DrawRects(PIC_MAX_RECTS, SCREEN_RECTS);
}

void VideoShow(VideoScreen screen, VideoSize size) {
    C3D_FrameBegin(0);
    g_times.gpu = (float)C3D_GetDrawingTime();
    u64 start = svcGetSystemTick();
    C3D_BindProgram(&g_shader);
    C3D_SetAttrInfo(&g_attributes);
    C3D_BufInfo *buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, g_pic.vertices, sizeof(PicVertex), 3, 0x210);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    C3D_Tex *picture = &g_target_texture;
    g_times.on_cpu = !PictureBuild(&g_pic);
    for (int i = 0; i < PIC_TEX_COUNT; i++) {
        if (g_pic.written[i].from < g_pic.written[i].to)
            GSPGPU_FlushDataCache((uint8 *)g_pic.textures[i] + g_pic.written[i].from,
                                  g_pic.written[i].to - g_pic.written[i].from);
    }
    if (g_times.on_cpu) {
        picture = &g_cpu_texture;
        PictureDraw(g_cpu_pixels);
        GSPGPU_FlushDataCache(g_cpu_pixels, TARGET_SIZE * TARGET_SIZE * 4);
        C3D_SyncDisplayTransfer(g_cpu_pixels, GX_BUFFER_DIM(TARGET_SIZE, TARGET_SIZE), (u32 *)g_cpu_texture.data,
                                GX_BUFFER_DIM(TARGET_SIZE, TARGET_SIZE),
                                GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                    GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8));
    } else {
        GSPGPU_FlushDataCache(g_pic.vertices, (u32)g_pic.rects * 4 * sizeof(PicVertex));
        DrawPicture();
    }
    DrawScreen(screen, size, picture);
    g_times.build = (float)Milliseconds(svcGetSystemTick() - start);
    C3D_FrameEnd(0);
}

VideoTimes VideoLastTimes(void) { return g_times; }

void VideoReadPicture(uint32 *pixels) {
    C3D_FrameSync();
    while (!C3D_FrameBegin(C3D_FRAME_NONBLOCK))
        gspWaitForVBlank();
    GSPGPU_InvalidateDataCache(g_cpu_pixels, TARGET_SIZE * TARGET_SIZE * 4);
    C3D_SyncDisplayTransfer((u32 *)g_target_texture.data, GX_BUFFER_DIM(TARGET_SIZE, TARGET_SIZE), g_cpu_pixels,
                            GX_BUFFER_DIM(TARGET_SIZE, TARGET_SIZE),
                            GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8));
    C3D_FrameEnd(0);
    GSPGPU_InvalidateDataCache(g_cpu_pixels, TARGET_SIZE * TARGET_SIZE * 4);
    memcpy(pixels, g_cpu_pixels, PIC_WIDTH * PIC_HEIGHT * 4);
}
