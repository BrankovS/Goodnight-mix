# Goodnight Mix v1.1.0 verification

- Built the iPod Video ARM plugin against Rockbox 4.0, model ID 15 and plugin API 273. The linker emitted Rockbox’s usual read/write/execute load-segment warning. The C build produced no diagnostics.
- Applied the patch to the pinned Rockbox tree and compared the resulting plugin source byte for byte with the standalone C file.
- Previewed and exported mixes in the iPod Video simulator for all six sources. Tested actual menu selection for Genre, sorted tag choices, inclusive year bounds, and a playlist with relative and absolute paths and a missing track.
- Opened all three player views in the iPod Video simulator. Upgraded v1.0.0 settings opened the stock Rockbox screen. The Standard Rockbox list and Radio style choices were saved.
- Ran a one-minute mix in each view using 28-second and 42-second tracks and a third track in the source playlist. Paused and resumed the first track. Decoded PCM showed the second track ending naturally after the timer, with no audio from the third track. The stock Rockbox screen remained active at the normal track transition.
- Checked the end-of-queue recovery path with a song that ended just before the listening minimum. The timer survived Rockbox leaving Now Playing and resumed playback with the next reviewed track.
- Reopened Goodnight Mix from native playback and confirmed that the resident timer stopped, closed its working catalog, and returned to setup.
- `python3 tests/test-clock.py` checks that the timer tracks real playback, including pauses, stalls, seeking, track changes, and tick wrap. Run `sha256sum --check v1.1.0.sha256` to verify the shipped binary, source, and patch.

Physical-device testing is pending.
