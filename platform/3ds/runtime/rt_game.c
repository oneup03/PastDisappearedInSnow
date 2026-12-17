/* What src/ calls that isn't here yet: the launcher's options, the stylus, the next part. */
#include "rt_game.h"

#include <stdio.h>

#include "bsx_wram.h"
#include "cpu_state.h"
#include "mouse.h"
#include "options.h"
#include "session.h"
#include "soundtrack.h"

static char g_language[16] = "en";

void RtGameSetLanguage(const char *language) { snprintf(g_language, sizeof(g_language), "%s", language); }
const char *OptionsLanguage(void) { return g_language; }
const char *OptionsAudioSource(void) { return "recording"; }

/* Albums in place of the broadcast's music are the PC version's only. */
float SoundtrackOnFrame(int part, int loop) {
    (void)part, (void)loop;
    return 0;
}
void SoundtrackStop(void) {}
void SoundtrackShutdown(void) {}

void MouseOnFrame(uint8 *ram) { (void)ram; }

/* The doubled pad number in X, as the original leaves it, and no motion. */
static RecompReturn NoMotion(CpuState *cpu) {
    cpu->X = (uint16)(WramRead16(cpu->ram, (uint32)cpu->S + 5) * 2);
    cpu->A = 0;
    cpu->S += 2;
    return RECOMP_RETURN_NORMAL;
}

RecompReturn HleMouseX(CpuState *cpu);
RecompReturn HleMouseY(CpuState *cpu);
RecompReturn HleMouseX(CpuState *cpu) { return NoMotion(cpu); }
RecompReturn HleMouseY(CpuState *cpu) { return NoMotion(cpu); }

static bool g_part_ended;
void SessionRequestNextPart(void) { g_part_ended = true; }
bool RtPartEnded(void) {
    bool ended = g_part_ended;
    g_part_ended = false;
    return ended;
}
void SessionCheckFiles(SessionFiles *files) { *files = (SessionFiles){0}; }
const char *SessionPartName(int part) {
    (void)part;
    return "";
}
