#!/bin/sh
# usage: runtime/build.sh GENERATED_DIR   (CC and CFLAGS may be overridden)
set -e
here=$(cd "$(dirname "$0")" && pwd)
gen=$1
ls "$gen"/*.c "$here"/machine.c "$here"/dos.c "$here"/video.c "$here"/bios.c "$here"/ems.c "$here"/cdrom.c "$here"/kcg.c "$here"/keyboard.c "$here"/mouse.c "$here"/mix.c "$here"/pcm86.c "$here"/pointer.c "$here"/smooth.c "$here"/host_headless.c |
    xargs -P "$(nproc)" -I{} sh -c '
        object="$3/$(basename "$2" .c).o"
        for input in "$2" "$1/cpu.h" "$1/machine.h"; do
            if [ ! -e "$object" ] || [ "$input" -nt "$object" ]; then
                exec "${CC:-gcc}" ${CFLAGS:--O1} -I "$1" -c "$2" -o "$object"
            fi
        done' _ "$here" {} "$gen"
"${CC:-gcc}" -o "$gen/policenauts" "$gen"/*.o
