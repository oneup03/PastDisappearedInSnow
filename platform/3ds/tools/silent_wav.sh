#!/bin/sh
# silent_wav.sh <out.wav>: half a second of silence (22050 Hz, mono, 16-bit PCM) for the
# CIA's banner sound. Made at build time because the repo ignores *.wav. Plain sh and
# octal escapes, so it runs under dash in the devkitPro image too.
set -e
out=$1
# RIFF size 36 + 22050 = 22086 (0x5646); rate 22050 (0x5622); 44100 bytes a second (0xAC44).
printf 'RIFF\106\126\000\000WAVEfmt \020\000\000\000\001\000\001\000\042\126\000\000\104\254\000\000\002\000\020\000data\042\126\000\000' > "$out"
head -c 22050 /dev/zero >> "$out"
