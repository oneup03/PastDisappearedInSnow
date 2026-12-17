PastVanishedSnow for Nintendo 3DS: work in progress
===================================================

BS Tantei Club: Yuki ni Kieta Kako on the 3DS. So far all three parts run with
their picture and sound, in English. There's no touch, saving or menus yet.

The program holds none of the game. It reads your own copy from the SD card.


What you need on the SD card
----------------------------

    sdmc:/3ds/PastVanishedSnow/PastVanishedSnow.3dsx   (from this zip)
    sdmc:/3ds/PastVanishedSnow/translation/            (from this zip)
    sdmc:/3ds/PastVanishedSnow/assets/fonts/           (from this zip)
    sdmc:/3ds/PastVanishedSnow/images/                 (yours, see below)
    sdmc:/3ds/PastVanishedSnow/audio/                  (yours, see below)
    sdmc:/3ds/PastVanishedSnow/data/                   (yours, see below)

The PC version makes the last three from your own game and recordings. With
that set up and working, run it like this, with any folder you like:

    BsTanteiClubSNESRecomp --export-3ds my-3ds-files

It takes a while the first time, as it cleans up the recordings. Then copy the
3ds folder inside my-3ds-files to the root of the SD card: about 400 MB. Don't
share it: it is your copy of the game.

Unzip this zip at the root of the SD card too. The CIA, if you use it instead
of the .3dsx, reads the same folder.

Without recordings the game has only the sounds it makes itself.


Controls
--------

    A, B, L, R, START, D-pad   as on the Super Famicom
    SELECT                     put the picture on the other screen
    X                          its size: exact, fitted, or stretched

The screen without the picture shows the clock and how long each frame takes.
