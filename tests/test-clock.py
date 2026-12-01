#!/usr/bin/env python3
"""Verify the clock from the shipped C source, including pauses and tick wrap."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


source = Path(__file__).resolve().parents[1] / 'goodnight_mix.c'
clock = re.search(
    r'(?s)struct listening_clock \{.*?\n\};\n\nstatic void observe_clock\(.*?\n\}',
    source.read_text(encoding='utf-8'),
)[0]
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
    return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    directory = Path(folder)
    test, exe = directory / 'timer.c', directory / 'timer.exe'
    test.write_text('#include <assert.h>\n#include <stdbool.h>\n#include <stdint.h>\n'
                    + clock + checks, encoding='utf-8')
    compiler = shlex.split(os.environ.get('CC', 'gcc'), posix=os.name != 'nt')
    subprocess.run([*compiler, '-std=c99', '-Wall', '-Wextra', '-Werror', str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('Timer checks passed.')
