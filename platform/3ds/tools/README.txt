PastVanishedSnow for Nintendo 3DS: speed test
=============================================

This is not the game yet. It runs the opening of BS Tantei Club: Yuki ni Kieta
Kako (Zenpen) from 0:00 to 6:45 of its clock as fast as it can, with no picture
and no sound, and measures how long each frame takes. It tells us whether the
3DS version can run at full speed on an Old 3DS.

The program holds none of the game. It reads your own copy from the SD card.


What you need on the SD card
----------------------------

    sdmc:/3ds/PastVanishedSnow/PastVanishedSnow.3dsx   (from this zip)
    sdmc:/3ds/PastVanishedSnow/translation/            (from this zip)
    sdmc:/3ds/PastVanishedSnow/assets/fonts/           (from this zip)
    sdmc:/3ds/PastVanishedSnow/images/zen.sfc          (yours, see below)

images/zen.sfc is the 1 MB image the PC version makes from your own Zenpen pack
(python3 tools/setup.py, or tools/build_image.py, writes it to images/ in the
PC version's folder). Copy it to the folder above. Don't share it: it is your
copy of the game.

Unzip this zip at the root of the SD card. The CIA, if you use it instead of
the .3dsx, reads the same folder.


Running it
----------

Start it from the Homebrew Launcher (or install the CIA and start it from the
HOME Menu). It runs for up to five minutes, then shows the results.

Held while it starts:
    R   on a New 3DS, run at 804 MHz with the L2 cache (normally off, so a
        New 3DS measures like an Old one)
    L   also read the CPU's own counters each frame (needs Luma3DS 8 or later)

START stops the run early, and quits once the results are shown.

The results are saved beside it:
    speedtest.txt   the report, to send back
    speedtest.bin   every frame's time, for a closer look
A run with L held writes speedtest-counters.txt and .bin instead.
