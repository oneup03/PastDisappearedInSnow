/* What src/ calls that the PC version has elsewhere: the launcher's options, the next part. */
#include "rt_game.h"

#include <stdio.h>

#include "bsx_wram.h"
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
