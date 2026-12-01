# Goodnight Mix v1.0.0 verification

- Built the iPod Video ARM plugin against Rockbox 4.0, model ID 15 and plugin API 273. The linker emitted Rockbox’s usual read/write/execute load-segment warning. The C build produced no diagnostics.
- Applied the patch to the pinned Rockbox tree and compared the resulting plugin source byte for byte with the standalone C file.
- Previewed and exported mixes in the iPod Video simulator for all six sources. Tested actual menu selection for Genre, sorted tag choices, inclusive year bounds, and a playlist with relative and absolute paths and a missing track.
- Ran a one-minute mix with two audible test tracks of 28 and 42 seconds and a third track in the source playlist. Paused and resumed the first track. The second track continued after the timer and ended naturally. Decoded PCM and the native playlist files showed that the third track never started.
- `python3 tests/test-clock.py` checks the timer’s pause, startup, and tick-wrap behavior. Run `sha256sum --check v1.0.0.sha256` to verify the shipped binary, source, and patch.

Physical-device testing is pending.
