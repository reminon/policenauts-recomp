#!/bin/sh
# Generate, build and run headless, feeding newly reached code back to the
# disassembler until a run adds none.
# usage: runtime/boot.sh PROGRAM.EXE FLOPPY_DIR GAME.cue FONT.ROM [ARGUMENTS]
# FLOPPY_DIR holds the unpacked floppy, including the sound driver AVSDRV.SYS.
# PN_WAV=FILE records the PCM sound (FILE is relative to out/).
# PN_SLICES limits the run length (default 1000000).
# PN_SHOTS=N saves the screen every N frames as out/shot-FRAME.ppm.
here=$(cd "$(dirname "$0")" && pwd)
out=$here/../out
tail=${5:-'/PQ:\pac\ /C'}
# NEC's driver is an MZ executable, the floppy's a flat image; each has its own
# list of code found at run time.
if [ "$(head -c 2 "$2/AVSDRV.SYS")" = MZ ]; then driver=necdrv; else driver=avsdrv; fi
mkdir -p "$out/save"
touch "$out/seeds.txt"
while :; do
    PYTHONPATH="$here/../tools" python3 -m pndis.gen "$1" "$2/AVSDRV.SYS" "$out/gen" "$here/../tools/$driver.seeds" "$here/../tools/itp.seeds" "$here/../tools/itp.patches" "$here/../tools/itp.hooks" "$out/seeds.txt" >"$out/gen.log" || exit 1
    "$here/build.sh" "$out/gen" || exit 1
    before=$(wc -l <"$out/seeds.txt")
    (cd "$out" && timeout "${PN_TIMEOUT:-900}" gen/policenauts "$1" "$2/AVSDRV.SYS" "$2" "$3" "$4" save "$tail" ${PN_SLICES:+"$PN_SLICES"} >run.log 2>&1)
    after=$(wc -l <"$out/seeds.txt")
    echo "seeds $after"
    [ "$after" -gt "$before" ] || break
done
cat "$out/run.log"
