# policenauts-android

Static recompilation of the PC-98 version of Policenauts to Android arm64.
No game files are stored here: use your own copy. `tools/itp.patches` and
`tools/itp.hooks` quote a few bytes of the program, to check that they fit it.

## Disassembler

Needs Python 3 and capstone.

    PYTHONPATH=tools python3 -m pndis ITP.EXE
    PYTHONPATH=tools python3 -m unittest discover tests

The report lists coverage per code region, jump tables, unresolved indirect
transfers, writes through CS and ranges not yet reached.

## Headless boot

Needs gcc, capstone, the program, the unpacked floppy and the CD image. The
script translates the whole program, builds it, runs it, and feeds any code it
reaches that was not translated back to the disassembler. Output goes to `out/`.

    runtime/boot.sh ITP.EXE FLOPPY_DIR GAME.cue font.rom

The cue sheet may name one image for the whole disc or one for each track; the
images must be beside it.

`FLOPPY_DIR` must also hold the game's sound driver, `AVSDRV.SYS`, which is
translated along with the program. `tools/fdi.py` unpacks a floppy image into
such a folder. PCM goes through a model of the PC-9801-86 sound board and is
mixed with the CD audio; `PN_WAV=sound.wav` records it in `out/`.

## Android

    android/build-apk.sh GAME_DIR

Needs an Android SDK with build-tools, `platforms;android-33` and an NDK, a JDK,
and Python 3 with capstone. The app needs Android 13 or later.

`GAME_DIR` holds the floppy image and `font.rom`. The result is
`out/Policenauts.apk`, which contains your game files: do not share it. Copy your
CD's `.cue` file and the `.bin` files it names (one, or one for each track) to
`/sdcard/Policenauts/` on the phone. Saves,
`policenauts.log` and `seeds.txt` (code the translation missed) are written there.

Lip sync needs NEC's own PC-9801-86 sound driver. If the floppy carries another
one, put NEC's MS-DOS 6.2 update, `updos62.exe`, in `GAME_DIR` as well: the
build takes the driver out of it (`tools/necdrv.py`).

Controls: drag to move the cursor, tap to click, tap with two fingers to
right-click. Rest a finger on the screen to fast-forward (four times the speed,
without sound) until you lift it; the settings can turn this off. With tap to point, a tap moves the cursor under the finger first,
whenever the game shows one. The back gesture opens the settings (cursor speed,
voice and music volume, tap to point, skip intro, smooth pans,
fast-forward). The game mixes
music and speech itself, so their volumes are set inside its own mixer
(`tools/itp.hooks`); sound effects follow the phone's volume.

## Credits

The models of the PC-98 hardware follow the behaviour of
[Neko Project II](http://www.retropc.net/yui/np2.html). Policenauts is Konami's game;
this project is not affiliated with Konami.

## License

The code in this repository is under the MIT license (`LICENSE`). It gives no
rights to the game.
