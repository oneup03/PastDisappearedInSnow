/* Player options. The launcher's Mods page is where the framework puts anything that
 * changes a game's picture or play, so these are features of a preloaded package
 * (mods/preloaded/packages/pvs.options) that this code implements.
 */
#include <stdbool.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "display_aspect.h"
#include "host_paths.h"
#include "mod_runtime.h"
#include "mouse.h"
#include "options.h"
#include "pacing.h"
#include "session.h"
#include "snes_rewind.h"
#include "text.h"

/* Four minutes of rewind instead of the framework's six seconds: one snapshot a
 * second, about 96 MB. The launcher's rewind rows still have the last word. */
enum {
    REWIND_DEPTH = 240,
    REWIND_INTERVAL = 60,
    FRAMEWORK_REWIND_DEPTH = 60,
    FRAMEWORK_REWIND_INTERVAL = 6,
    LAUNCHER_REWIND_DEPTH = 50,
    LAUNCHER_REWIND_INTERVAL = 15,
};


/* The launcher always shows assets/img/boxart.tga, so put the chosen language's art there for
 * next time. Options are only readable once the game is running. */
void OptionsChooseBoxArt(void) {
    char leaf[64], from[1024], to[1024];
    snprintf(leaf, sizeof(leaf), "assets/img/boxart_%s.tga", OptionsLanguage());
    AssetPath(leaf, from, sizeof(from));
    AssetPath("assets/img/boxart.tga", to, sizeof(to));
    FILE *in = fopen(from, "rb");
    if (!in) {
        /* A language with no art of its own shows the English. */
        AssetPath("assets/img/boxart_en.tga", from, sizeof(from));
        in = fopen(from, "rb");
    }
    if (!in)
        return;
    static uint8 buffer[4 << 20];
    size_t size = fread(buffer, 1, sizeof(buffer), in);
    fclose(in);
    /* Only when it differs, so nothing is written on an ordinary start. */
    static uint8 current[4 << 20];
    FILE *old = fopen(to, "rb");
    size_t old_size = old ? fread(current, 1, sizeof(current), old) : 0;
    if (old)
        fclose(old);
    if (old_size == size && memcmp(buffer, current, size) == 0)
        return;
    FILE *out = fopen(to, "wb");
    if (out) {
        fwrite(buffer, 1, size, out);
        fclose(out);
    }
}

char g_options_region[96] = "Japan";

/* "Kouhen", "Chuuhen and Kouhen", "Zenpen, Chuuhen and Kouhen". */
static void ListParts(const bool present[PART_COUNT], bool want, char *out, size_t size) {
    int count = 0, done = 0;
    for (int part = 0; part < PART_COUNT; part++)
        count += present[part] == want;
    out[0] = 0;
    for (int part = 0; part < PART_COUNT; part++) {
        if (present[part] != want)
            continue;
        done++;
        const char *joint = done == 1 ? "" : done == count ? " and " : ", ";
        snprintf(out + strlen(out), size - strlen(out), "%s%s", joint, SessionPartName(part));
    }
}

/* Japan, then all good or what's missing. Recordings are optional. */
static void DescribeFiles(void) {
    SessionFiles files;
    SessionCheckFiles(&files);
    char missing[64];
    int images = 0, recordings = 0;
    for (int part = 0; part < PART_COUNT; part++) {
        images += files.image[part];
        recordings += files.recording[part];
    }
    if (images < PART_COUNT) {
        ListParts(files.image, false, missing, sizeof(missing));
        snprintf(g_options_region, sizeof(g_options_region), "Japan - %s missing: run setup", missing);
    } else if (recordings == PART_COUNT) {
        snprintf(g_options_region, sizeof(g_options_region), "Japan - all 3 parts and recordings");
    } else if (recordings == 0) {
        snprintf(g_options_region, sizeof(g_options_region), "Japan - all 3 parts, no recordings");
    } else {
        ListParts(files.recording, false, missing, sizeof(missing));
        snprintf(g_options_region, sizeof(g_options_region), "Japan - all 3 parts, no %s recording", missing);
    }
}

/* The host's stock [GamepadMap] gives the pad's buttons to all twelve of the SNES's, but this
 * game never reads X, Y or SELECT. So once, while the file still has the stock layout, the pad
 * gets the host's commands instead: View for save states (where X saves and A loads), Y for the
 * game's menu, the left trigger for rewind and the right for fast forward while it's held. The
 * left face button becomes X, so the save-state browser can still save. A layout anyone has
 * changed is left alone, and so is one this has already written. */
static const char kStockControls[] = "DpadUp,DpadDown,DpadLeft,DpadRight,Back,Start,B,A,Y,X,Lb,Rb";
static const char kLayoutMark[] = "# BS Tantei Club's pad layout";

static bool IsStockControls(const char *line) {
    const char *at = strchr(line, '=');
    if (!at)
        return false;
    char packed[128];
    size_t n = 0;
    for (at++; *at && *at != '\n' && *at != '\r' && n + 1 < sizeof(packed); at++) {
        if (*at != ' ' && *at != '\t')
            packed[n++] = *at;
    }
    packed[n] = 0;
    return strcmp(packed, kStockControls) == 0;
}

static void UseOurPadLayout(void) {
    char path[1024];
    if (!snesrecomp_exe_dir_path("config.ini", path, sizeof(path)))
        return;
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = size > 0 ? (char *)malloc((size_t)size + 1) : NULL;
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(text);
        return;
    }
    fclose(f);
    text[size] = 0;
    char *section = strstr(text, "[GamepadMap]");
    char *controls = section ? strstr(section, "\nControls =") : NULL;
    if (strstr(text, kLayoutMark) || !controls || !IsStockControls(controls + 1)) {
        free(text);
        return;
    }
    char *after = strchr(controls + 1, '\n');
    char *p2 = strstr(section, "\nControlsP2 =");
    if (p2 && IsStockControls(p2 + 1) && after && p2 == after) {
        char *p2_end = strchr(p2 + 1, '\n');
        after = p2_end ? p2_end : p2 + strlen(p2);
    }
    FILE *out = fopen(path, "wb");
    if (!out) {
        free(text);
        return;
    }
    fwrite(text, 1, (size_t)(controls + 1 - text), out);
    fprintf(out, "%s: the game never reads X, Y or SELECT, so those buttons open save states\n"
                 "# (View; X saves there, A loads), the game's menu (Y), rewind (left trigger) and fast\n"
                 "# forward (right trigger, held). START also moves on in Unlimited Time.\n"
                 "Controls =   DpadUp, DpadDown, DpadLeft, DpadRight, , Start, B, A, X, , Lb, Rb\n"
                 "ControlsP2 = DpadUp, DpadDown, DpadLeft, DpadRight, , Start, B, A, X, , Lb, Rb\n"
                 "SaveStateMenu = Back\n"
                 "OpenLauncher = Y\n"
                 "Rewind = L2\n"
                 "Turbo = R2", kLayoutMark);
    if (after)
        fputs(after, out);
    else
        fputs("\n", out);
    fclose(out);
    free(text);
    ConfigReloadGamepadMap(path);
    fprintf(stderr, "[options] pad layout: View save states, Y menu, triggers rewind and fast forward\n");
}

void OptionsAfterConfig(void) {
    UseOurPadLayout();
    DescribeFiles();
    fprintf(stderr, "[files] %s\n", g_options_region);
    /* These values mean nobody has chosen otherwise. */
    if (g_config.rewind_depth == FRAMEWORK_REWIND_DEPTH && g_config.rewind_interval == FRAMEWORK_REWIND_INTERVAL) {
        g_config.rewind_depth = REWIND_DEPTH;
        g_config.rewind_interval = REWIND_INTERVAL;
    }
}

void OptionsBeforeFrame(void) {
    if (g_config.rewind_depth != LAUNCHER_REWIND_DEPTH || g_config.rewind_interval != LAUNCHER_REWIND_INTERVAL)
        return;
    g_config.rewind_depth = REWIND_DEPTH;
    g_config.rewind_interval = REWIND_INTERVAL;
    snes_rewind_set_defaults(g_config.rewind_enabled, REWIND_DEPTH, REWIND_INTERVAL);
    snes_rewind_shutdown();
    snes_rewind_configure();
}

const char *OptionsLanguage(void) {
    /* Development aid: PVS_LANGUAGE overrides the launcher. */
    static char language[32];
    const char *chosen = getenv("PVS_LANGUAGE");
    if (chosen)
        return chosen;
    if (snes_mod_runtime_feature_option_value_c("pvs.options", "language", "lang", language, sizeof(language)) > 0)
        return language;
    return "ja";
}

const char *OptionsAudioSource(void) {
    /* Development aid: PVS_AUDIO overrides the launcher. */
    static char source[32];
    const char *chosen = getenv("PVS_AUDIO");
    if (chosen)
        return chosen;
    if (snes_mod_runtime_feature_option_value_c("pvs.options", "audio", "source", source, sizeof(source)) > 0)
        return source;
    return "recording";
}

const char *OptionsSoundtrack(void) {
    /* Development aid: PVS_SOUNDTRACK overrides the launcher. */
    static char version[32];
    const char *chosen = getenv("PVS_SOUNDTRACK");
    if (chosen)
        return chosen;
    if (snes_mod_runtime_feature_option_value_c("pvs.options", "audio", "soundtrack", version, sizeof(version)) > 0)
        return version;
    return "recording";
}

static void ApplyStartOption(void) {
    char from[16];
    if (snes_mod_runtime_feature_option_value_c("pvs.options", "start", "from", from, sizeof(from)) > 0)
        SessionSetStart(from);
}

static void ApplyPacingOption(void) {
    char mode[16];
    if (snes_mod_runtime_feature_option_value_c("pvs.options", "pacing", "mode", mode, sizeof(mode)) > 0)
        PacingSetMode(strcmp(mode, "unlimited") == 0 ? PACING_UNLIMITED : PACING_REAL_TIME);
}

/* The language and audio source are read straight from their options when a part's image loads. */
static void NoAction(void) {}

static void ResetOptions(void) {
    PacingSetMode(PACING_REAL_TIME);
}

SNES_MOD_CONSTRUCTOR(RegisterOptions) {
    snes_mod_register_reset_callback(ResetOptions);
    snes_mod_register_activation_plugin("pvs.pacing", ApplyPacingOption);
    snes_mod_register_activation_plugin("pvs.start", ApplyStartOption);
    snes_mod_register_presentation_plugin("pvs.language", NoAction);
    snes_mod_register_presentation_plugin("pvs.audio", NoAction);
}

void OptionsComputeViewport(int frame_w, int frame_h, int drawable_w, int drawable_h,
                            SnesDisplayViewport *viewport) {
    MouseSetViewport(frame_w, frame_h, viewport);
}
