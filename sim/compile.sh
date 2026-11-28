#!/bin/bash
# Builds the PTSCD simulator. littlefs is a git submodule: git submodule update --init
set -e
cd "$(dirname "$0")"
gcc -std=c11 -Wall -Wextra -Og -g -I ./littlefs/ \
    main.c ptscd.c littlefs/lfs.c littlefs/lfs_util.c littlefs/bd/lfs_emubd.c \
    -o sim
