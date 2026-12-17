PastVanishedSnow for Nintendo 3DS: work in progress
===================================================

BS Tantei Club: Yuki ni Kieta Kako on the 3DS. So far all three parts run with
their picture, in English. There's no sound, touch, saving or menus yet.

The program holds none of the game. It reads your own copy from the SD card.


What you need on the SD card
----------------------------

    sdmc:/3ds/PastVanishedSnow/PastVanishedSnow.3dsx   (from this zip)
    sdmc:/3ds/PastVanishedSnow/translation/            (from this zip)
    sdmc:/3ds/PastVanishedSnow/assets/fonts/           (from this zip)
    sdmc:/3ds/PastVanishedSnow/images/                 (yours, see below)

images/ is the folder the PC version makes from your own packs (python3
tools/setup.py, or tools/build_image.py): zen.sfc, chu.sfc and kou.sfc, 1 MB
each. Any one of them is enough to play that part. Don't share them: they are
your copy of the game.

Unzip this zip at the root of the SD card, then add images/. The CIA, if you
use it instead of the .3dsx, reads the same folder.


Controls
--------

    A, B, L, R, START, D-pad   as on the Super Famicom
    SELECT                     put the picture on the other screen
    X                          its size: exact, fitted, or stretched

The screen without the picture shows the clock and how long each frame takes.
