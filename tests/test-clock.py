#!/usr/bin/env python3
"""Verify the shipped wall and media clocks, including pauses and seeking."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


source = (Path(__file__).resolve().parents[1] / 'goodnight_mix.c').read_text(encoding='utf-8')
clock = re.search(
    r'(?s)struct listening_clock \{.*?\nstatic bool start_track',
    source,
)[0]
clock = clock.removesuffix('static bool start_track')
checks = r'''
int main(void) {
    struct listening_clock clock = {0};
    observe_clock(&clock, 500, false);
    observe_clock(&clock, 900, true);
    assert(clock.elapsed == 0);
    observe_clock(&clock, 950, true);
    observe_clock(&clock, 1000, false);
    observe_clock(&clock, 3000, false);
    observe_clock(&clock, 3500, true);
    assert(clock.elapsed == 50);
    observe_clock(&clock, 3530, true);
    assert(clock.elapsed == 80);

    clock = (struct listening_clock){0};
    observe_clock(&clock, UINT32_MAX - 2, true);
    observe_clock(&clock, 7, true);
    assert(clock.elapsed == 10);

    struct media_clock media = {0};
    clock = (struct listening_clock){0};
    observe_clock(&clock, 0, true);
    observe_clock(&clock, 6000, true);
    observe_media_clock(&media, 0, 1, 0, true);
    observe_media_clock(&media, 2000, 1, 0, true);
    observe_media_clock(&media, 6000, 1, 39700, true);
    assert(heard_ms(&clock, &media) == 39700);

    observe_media_clock(&media, 6010, 1, 39700, false);
    observe_media_clock(&media, 7000, 1, 39750, false);
    observe_media_clock(&media, 7100, 1, 39800, true);
    assert(media.elapsed == 39700);
    observe_media_clock(&media, 7110, 1, 45500, true);
    observe_media_clock(&media, 7120, 1, 44500, true);
    observe_media_clock(&media, 7130, 1, 44600, true);
    observe_media_clock(&media, 7140, 2, 20100, true);
    assert(media.elapsed == 39800);

    observe_media_clock(&media, UINT32_MAX - 2, 3, 100, true);
    observe_media_clock(&media, 7, 3, 200, true);
    assert(media.elapsed == 39900);
    clock.elapsed = 100;
    assert(heard_ms(&clock, &media) == 1000);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    directory = Path(folder)
    test, exe = directory / 'timer.c', directory / 'timer.exe'
    test.write_text('#include <assert.h>\n#include <stdbool.h>\n#include <stdint.h>\n'
                    '#define HZ 100\n#define MIN(a,b) ((a) < (b) ? (a) : (b))\n'
                    + clock + checks, encoding='utf-8')
    compiler = shlex.split(os.environ.get('CC', 'gcc'), posix=os.name != 'nt')
    subprocess.run([*compiler, '-std=c99', '-Wall', '-Wextra', '-Werror', str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('Timer checks passed.')
