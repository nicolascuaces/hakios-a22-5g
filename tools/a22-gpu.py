#!/usr/bin/env python3
"""
A22: the Mali-G57 GPU, step 1 -- turn it on from XNU and make it run its first two jobs.
Adds to bsd/dev/redwood_mali.c the MT6833 power-up (redwood_mali_a22.h, boot-arg mali=2);
everything else in the driver (GPU registers, jobs, page tables) is the Infinix's.

  python3 a22-gpu.py ~/dev/hakios          -> only checks
  python3 a22-gpu.py ~/dev/hakios apply    -> applies (saves redwood_mali.c.gpu.orig the first time)
"""
import os
import shutil
import sys

XNU = "xnu-src/xnu-8796.121.2"
DEST = XNU + "/bsd/dev/redwood_mali.c"

CHANGES = [
    ("static void\nmali_thread(",
     '#include "redwood_mali_a22.h"   /* A22: MT6833 power-up, boot-arg mali=2 */\n\nstatic void\nmali_thread('),
    ("\tmali_up();\n\tprintf(\"mali: came up to step %u of 6\\n\", reached);\n\tif (reached >= 6) {",
     "\tuint32_t start = 0;\n\n"
     "\t(void)PE_parse_boot_argn(\"mali_start\", &start, sizeof(start));\n"
     "\tif (mali_mode == 2) {\n\t\tmali_up_a22();\n\t} else {\n\t\tmali_up();\n\t}\n"
     "\tprintf(\"mali: came up to step %u of 6\\n\", reached);\n"
     "\tif (reached >= 6 && (mali_mode != 2 || start)) {"),
    ("\tif (kernel_thread_start(mali_thread, NULL, &thread) == KERN_SUCCESS) {",
     "\tmali_mode = on;\n\tif (kernel_thread_start(mali_thread, NULL, &thread) == KERN_SUCCESS) {"),
]


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    root = os.path.expanduser(sys.argv[1])
    do_apply = len(sys.argv) > 2 and sys.argv[2] in ("apply", "aplicar")
    here = os.path.dirname(os.path.abspath(__file__))
    cabecera = os.path.join(here, "redwood_mali_a22.h")
    if not os.path.isfile(cabecera):
        raise SystemExit("redwood_mali_a22.h is missing next to this script")
    path = os.path.join(root, DEST)
    if not os.path.isfile(path):
        raise SystemExit("MISSING | " + DEST)
    text = open(path, encoding="utf-8").read()
    missing = 0
    for old, new in CHANGES:
        if new in text:
            print("was there  |", new.strip().splitlines()[0][:60])
            continue
        n = text.count(old)
        if n != 1:
            print("NOT FOUND (%d times) |" % n, old.strip().splitlines()[0][:60])
            missing += 1
            continue
        text = text.replace(old, new)
        print("changes    |", new.strip().splitlines()[0][:60])
    if missing:
        raise SystemExit("\n%d change(s) do not fit: touching nothing. Send me this output." % missing)
    if not do_apply:
        print("\nEverything fits. To apply it: python3 a22-gpu.py %s apply" % sys.argv[1])
        return
    if not os.path.exists(path + ".gpu.orig"):
        shutil.copy2(path, path + ".gpu.orig")
    open(path, "w", encoding="utf-8").write(text)
    shutil.copy2(cabecera, os.path.join(root, XNU, "bsd/dev/redwood_mali_a22.h"))
    print("copied     |", XNU + "/bsd/dev/redwood_mali_a22.h")
    print("\nApplied. Now: ./xnu-build.sh -j8 -k, ./xl_x6826b build and XNU_ARGS with mali=2")


if __name__ == "__main__":
    main()
