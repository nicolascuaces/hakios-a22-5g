#!/usr/bin/env python3
"""
A22: raises the two Cortex-A76 (cpu6-7) from 725 MHz to their real speed before jumping to XNU.

  python3 a22-bigclk.py ~/dev/hakios          -> only checks
  python3 a22-bigclk.py ~/dev/hakios apply    -> applies (saves mtkloader.c.bigclk.orig the first time)

Copies mtka22clk.h (next to this script) into mtkloader/. The speed is chosen at compile time:
-DA22_BIG_MHZ=1418 (gentle test), 2000 (default) or 0 (touch nothing).
"""
import os
import re
import shutil
import sys

OLD_INC = "static void __attribute__((noreturn)) run_xnu(void)\n"
NEW_INC = '#include "mtka22clk.h"             /* A22: clock and voltage of the A76s */\n\n' + OLD_INC
OLD_CALL = re.compile(r"#if 0 /\* A22[^\n]*\*/\n\tbig_cores_clock\(\);\n#endif\n")
NEW_CALL = "#if A22_BIG_MHZ\n\ta22_big_cores_clock();      /* A22: the A76s at their speed */\n#endif\n"


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    root = os.path.expanduser(sys.argv[1])
    do_apply = len(sys.argv) > 2 and sys.argv[2] in ("apply", "aplicar")
    here = os.path.dirname(os.path.abspath(__file__))
    if not os.path.isfile(os.path.join(here, "mtka22clk.h")):
        raise SystemExit("mtka22clk.h is missing next to this script")
    path = os.path.join(root, "mtkloader", "mtkloader.c")
    if not os.path.isfile(path):
        raise SystemExit("MISSING | mtkloader/mtkloader.c")
    text = open(path, encoding="utf-8").read()
    missing = 0
    for old, new in ((OLD_INC, NEW_INC), (OLD_CALL, NEW_CALL)):
        if new in text:
            print("was there  |", new.strip().splitlines()[0][:60])
            continue
        if isinstance(old, str):
            n = text.count(old)
            etiqueta = old.strip().splitlines()[0][:60]
        else:
            n = len(old.findall(text))
            etiqueta = "#if 0 /* A22 ... */ big_cores_clock();"
        if n != 1:
            print("NOT FOUND (%d times) |" % n, etiqueta)
            missing += 1
            continue
        if isinstance(old, str):
            text = text.replace(old, new)
        else:
            text = old.sub(lambda _: new, text)
        print("changes    |", new.strip().splitlines()[0][:60])
    if missing:
        raise SystemExit("\n%d change(s) do not fit: touching nothing. Send me this output." % missing)
    if not do_apply:
        print("\nEverything fits. To apply it: python3 a22-bigclk.py %s apply" % sys.argv[1])
        return
    if not os.path.exists(path + ".bigclk.orig"):
        shutil.copy2(path, path + ".bigclk.orig")
    open(path, "w", encoding="utf-8").write(text)
    shutil.copy2(os.path.join(here, "mtka22clk.h"), os.path.join(root, "mtkloader", "mtka22clk.h"))
    print("copied     | mtkloader/mtka22clk.h")
    print("\nApplied. Now redo the cycle with tools/xnu-cycle-a22.sh")


if __name__ == "__main__":
    main()
