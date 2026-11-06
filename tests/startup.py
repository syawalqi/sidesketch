"""Deterministic paused GTK startup for ordinary and GCC-sanitized binaries."""
import os
from pathlib import Path
import subprocess
import shlex
from integration import BIN


def startup_interposer(root):
    source = Path(root) / 'pause.c'
    source.write_text('''#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int gtk_init_check(int *argc, char ***argv) {
  const char *marker = getenv("SS_TEST_PAUSE_MARKER");
  if (marker) {
    FILE *file = fopen(marker, "w");
    if (file) { fprintf(file, "%ld", (long)getpid()); fclose(file); }
    raise(SIGSTOP);
  }
  int (*original)(int *, char ***) = dlsym(RTLD_NEXT, "gtk_init_check");
  return original(argc, argv);
}
''')
    library = Path(root) / 'pause.so'
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-shared', '-fPIC', str(source), '-ldl', '-o', str(library)], check=True)
    return library


def paused_environment(env, library, marker):
    # ASan must precede the interposer in the loader order. Obtain the runtime
    # actually linked by the tested binary rather than guessing a GCC version.
    linked = subprocess.check_output(['ldd', BIN], text=True)
    runtime = next((line.split('=>', 1)[1].strip().split()[0]
                    for line in linked.splitlines() if 'libasan.so' in line and '=>' in line), None)
    preload = [runtime, str(library), env.get('LD_PRELOAD')]
    return env | {'LD_PRELOAD': ':'.join(value for value in preload if value),
                  'SS_TEST_PAUSE_MARKER': str(marker)}
