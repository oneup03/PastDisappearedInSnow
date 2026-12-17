/* Runs on the console: does what source/video.c asks of the GPU a piece at a time, to find out which
 * piece a console won't do, as an emulator does them all. What happened goes into gpu_steps.txt. A
 * piece that stops the GPU ends the run, and the next run goes on from the one after it.
 * `make steps` builds it. */
#include "../source/video.c"

#include <stdio.h>
#include <stdlib.h>

#include "gpu_steps_shbin.h"

#define LOG "sdmc:/3ds/PastVanishedSnow/gpu_steps.txt"

u32 __stacksize__ = 512 * 1024;

typedef struct PlainVertex {
    float x, y, z;
    uint8 r, g, b, a;
} PlainVertex;

static shaderProgram_s g_plain;
static int g_plain_projection;
static PlainVertex *g_plain_vertices;
static PicVertex *g_list;  /* two triangles a rectangle, with no indices */

static void PlainState(void) {
    C3D_BindProgram(&g_plain);
    C3D_AttrInfo *attributes = C3D_GetAttrInfo();
    AttrInfo_Init(attributes);
    AttrInfo_AddLoader(attributes, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(attributes, 1, GPU_UNSIGNED_BYTE, 4);
    C3D_BufInfo *buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, g_plain_vertices, sizeof(PlainVertex), 2, 0x10);
}

static void OurState(const void *vertices) {
    C3D_BindProgram(&g_shader);
    C3D_SetAttrInfo(&g_attributes);
    C3D_BufInfo *buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, vertices, sizeof(PicVertex), 3, 0x210);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
}

static void Combine(GPU_TEVSRC from) {
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, from, from, from);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    for (int i = 1; i < 6; i++)
        C3D_TexEnvInit(C3D_GetTexEnv(i));
}

static void OnTop(int projection) {
    C3D_RenderTargetClear(g_screens[VIDEO_TOP], C3D_CLEAR_COLOR, 0x203040FF, 0);
    C3D_FrameDrawOn(g_screens[VIDEO_TOP]);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, projection, &g_to_screen[VIDEO_TOP]);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_CullFace(GPU_CULL_NONE);
}

static void SetRects(void) {
    const PicVertex corners[4] = {
        {20, 20, 0, 0, 0, 0, 0, 0, 255, 64, 64, 255}, {220, 20, 0, 0, 200, 0, 200, 0, 64, 255, 64, 255},
        {20, 220, 0, 0, 0, 200, 0, 200, 64, 64, 255, 255}, {220, 220, 0, 0, 200, 200, 200, 200, 255, 255, 64, 255},
    };
    static const uint8 kOrder[6] = {0, 2, 1, 1, 2, 3};
    memcpy(g_pic.vertices, corners, sizeof(corners));
    for (int i = 0; i < 6; i++)
        g_list[i] = corners[kOrder[i]];
    GSPGPU_FlushDataCache(g_pic.vertices, sizeof(corners));
    GSPGPU_FlushDataCache(g_list, 6 * sizeof(PicVertex));
}

static void Nothing(void) {}
static void ClearOnly(void) { C3D_RenderTargetClear(g_screens[VIDEO_TOP], C3D_CLEAR_COLOR, 0x800000FF, 0); }
static void ClearAndShow(void) {
    ClearOnly();
    C3D_FrameDrawOn(g_screens[VIDEO_TOP]);
}
static void ClearWithDepth(void) { C3D_RenderTargetClear(g_target, C3D_CLEAR_ALL, 0x000000FF, 0); }
static void Upload32(void) {
    Upload(g_cpu_pixels, TARGET_SIZE, TARGET_SIZE, (u32 *)g_cpu_texture.data, GX_TRANSFER_FMT_RGBA8, TARGET_SIZE * TARGET_SIZE * 4);
}
static void Upload16(void) {
    Upload((u32 *)(uintptr_t)g_canvases[0].pixels, CANVAS_STRIDE, CANVAS_ROWS, (u32 *)g_canvas_textures[0].data, GX_TRANSFER_FMT_RGB5A1,
           CANVAS_STRIDE * CANVAS_ROWS * 2);
}
static void PlainTriangle(void) {
    OnTop(g_plain_projection);
    PlainState();
    Combine(GPU_PRIMARY_COLOR);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 3);
}
static void OurShader(void) {
    OnTop(g_projection);
    OurState(g_list);
    Combine(GPU_PRIMARY_COLOR);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
}
static void OurIndices(void) {
    OnTop(g_projection);
    OurState(g_pic.vertices);
    Combine(GPU_PRIMARY_COLOR);
    DrawRects(0, 1);
}
static void FarIndices(void) {
    memcpy(g_pic.vertices + PIC_MAX_RECTS * 4, g_pic.vertices, 4 * sizeof(PicVertex));
    GSPGPU_FlushDataCache(g_pic.vertices + PIC_MAX_RECTS * 4, 4 * sizeof(PicVertex));
    OnTop(g_projection);
    OurState(g_pic.vertices);
    Combine(GPU_PRIMARY_COLOR);
    DrawRects(PIC_MAX_RECTS, 1);
}
static void LinearTexture(void) {
    OnTop(g_projection);
    OurState(g_list);
    Combine(GPU_TEXTURE0);
    C3D_TexBind(0, &g_textures[0]);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
}
static void VramTexture(void) {
    OnTop(g_projection);
    OurState(g_list);
    Combine(GPU_TEXTURE0);
    C3D_TexBind(0, &g_canvas_textures[0]);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
}
static void BothClears(void) {
    for (int i = 0; i < 2; i++) {
        C3D_RenderTargetClear(g_screens[i], C3D_CLEAR_COLOR, 0x004000FF, 0);
        C3D_FrameDrawOn(g_screens[i]);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_projection, &g_to_screen[i]);
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        OurState(g_list);
        Combine(GPU_PRIMARY_COLOR);
        C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
    }
}
static void IntoPicture(void) {
    OurState(g_list);
    C3D_RenderTargetClear(g_target, C3D_CLEAR_ALL, 0x000000FF, 0);
    C3D_FrameDrawOn(g_target);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_projection, &g_to_picture);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    Combine(GPU_PRIMARY_COLOR);
    C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
}
static void WholePicture(void) {
    static const uint8 kFlags[4] = {0, PIC_SPRITES, PIC_BACKDROP, PIC_ADD_BG3};
    OurState(g_pic.vertices);
    g_pic.draw_count = 4;
    for (int i = 0; i < 4; i++)
        g_pic.draws[i] = (PicDraw){PIC_TEX_BG1_LOW, kFlags[i], 0, 1};
    DrawPicture();
}

static const struct {
    const char *name;
    void (*run)(void);
} kSteps[] = {
    {"an empty frame", Nothing},
    {"clearing a screen", ClearOnly},
    {"clearing and showing it", ClearAndShow},
    {"clearing colour and depth", ClearWithDepth},
    {"a 32-bit upload", Upload32},
    {"a 16-bit upload", Upload16},
    {"a plain triangle", PlainTriangle},
    {"our shader and vertices", OurShader},
    {"with indices", OurIndices},
    {"with far indices", FarIndices},
    {"a texture in linear memory", LinearTexture},
    {"a texture in video memory", VramTexture},
    {"both screens", BothClears},
    {"into the picture", IntoPicture},
    {"all the picture's states", WholePicture},
    {"VideoShow", NULL},
};
enum { STEPS = sizeof(kSteps) / sizeof(kSteps[0]) };

static void Log(const char *text) {
    FILE *f = fopen(LOG, "a");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* Where the last run stopped: the steps begun and the steps finished are a line each. */
static int FirstStep(void) {
    char line[160];
    int begun = -1, number;
    FILE *f = fopen(LOG, "r");
    while (f && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "step %d", &number) == 1)
            begun = number;
    }
    if (f)
        fclose(f);
    return begun + 1;
}

static void Stopped(int step) {
    static const struct {
        const char *name;
        u32 at;
    } kRegisters[] = {
        {"fill 0", 0x400010}, {"fill 0 control", 0x40001C}, {"fill 1", 0x400020}, {"fill 1 control", 0x40002C}, {"busy", 0x400034},
        {"transfer in", 0x400C00}, {"transfer out", 0x400C04}, {"transfer out size", 0x400C08}, {"transfer in size", 0x400C0C},
        {"transfer flags", 0x400C10}, {"transfer control", 0x400C18}, {"interrupts", 0x401000}, {"shader", 0x401114},
        {"list size", 0x4018E0}, {"list at", 0x4018E8}, {"list run", 0x4018F0},
    };
    char text[160];
    for (size_t i = 0; i < sizeof(kRegisters) / sizeof(kRegisters[0]); i++) {
        u32 value = 0;
        GSPGPU_ReadHWRegs(kRegisters[i].at, &value, 4);
        snprintf(text, sizeof(text), "   %s %08lx\n", kRegisters[i].name, (unsigned long)value);
        Log(text);
    }
    consoleInit(GFX_BOTTOM, NULL);
    printf("\n The GPU stopped at step %d of %d:\n %s.\n\n That's logged. Press START, turn the\n console off and on, and run this again:\n"
           " it goes on from the next step.\n\n It's done when it says so.\n", step + 1, STEPS, kSteps[step].name);
}

int main(void) {
    gfxInitDefault();
    const int first = FirstStep();
    if (first == 0)
        Log("Built " __DATE__ " " __TIME__ "\n");
    bool good = VideoInit();
    DVLB_s *file = DVLB_ParseFile((u32 *)(uintptr_t)gpu_steps_shbin, gpu_steps_shbin_size);
    shaderProgramInit(&g_plain);
    shaderProgramSetVsh(&g_plain, &file->DVLE[0]);
    g_plain_projection = shaderInstanceGetUniformLocation(g_plain.vertexShader, "projection");
    g_plain_vertices = (PlainVertex *)linearAlloc(3 * sizeof(PlainVertex));
    g_list = (PicVertex *)linearAlloc(6 * sizeof(PicVertex));
    const PlainVertex triangle[3] = {{200, 20, 0.5f, 255, 0, 0, 255}, {50, 220, 0.5f, 0, 255, 0, 255}, {350, 220, 0.5f, 0, 0, 255, 255}};
    memcpy(g_plain_vertices, triangle, sizeof(triangle));
    GSPGPU_FlushDataCache(g_plain_vertices, sizeof(triangle));
    SetRects();
    if (!good)
        Log("VideoInit failed\n");
    int step = first;
    for (; good && step < STEPS && aptMainLoop(); step++) {
        char text[160];
        snprintf(text, sizeof(text), "step %d %s\n", step, kSteps[step].name);
        Log(text);
        if (kSteps[step].run) {
            C3D_FrameBegin(0);
            kSteps[step].run();
            C3D_FrameEnd(0);
        } else {
            VideoShow(VIDEO_NEITHER, VIDEO_EXACT, false);
        }
        good = VideoAnswers();
        Log(good ? "   good\n" : "   STOPPED\n");
        if (!good)
            break;
        for (int i = 0; i < 30; i++)
            gspWaitForVBlank();
    }
    if (good) {
        Log("done\n");
        consoleInit(GFX_BOTTOM, NULL);
        printf("\n Done: every step has been tried.\n\n Please send gpu_steps.txt, which is in\n 3ds/PastVanishedSnow on the SD card.\n\n Press START to leave.\n");
    } else if (step < STEPS) {
        Stopped(step);
    }
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gspWaitForVBlank();
    }
    gfxExit();
    return 0;
}
