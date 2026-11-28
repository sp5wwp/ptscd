# Portable, Transferable, Standardized Codeplug Description

PTSCD is an open-source codeplug standard designed for low resource radio devices.

## Important fork information

This is a fork of the original proposal by Morgan Diepart ON4MOD et al.
The specification has been rewritten, and the simulator has been rewritten to match it.

## Contents

- `doc/main.md` - the specification.
- `sim/` - reference implementation and simulator, written in C.
  - `ptscd.c`, `ptscd.h` - reading and editing a Part 1 codeplug on littlefs,
    converting it to a Part 2 image and validating a Part 2 image in place.
    Intended for OpenRTX and similar firmware (little-endian, e.g. STM32/Cortex-M4).
  - `main.c` - builds a codeplug on an emulated 16 MB flash, edits it, reports flash
    usage and wear, then exports and validates a Part 2 image (`codeplug.p2`).

## Building the simulator

```
git submodule update --init
cd sim
./compile.sh
./sim [number of generated channels, default 1000]
```
