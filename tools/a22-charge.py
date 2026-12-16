#!/usr/bin/env python3
"""
A22: MT6360 charger (not RT9471). New driver bsd/dev/redwood_a22charge.c, boot-arg a22chg_step=N.
Step 1 (READ-ONLY): the I2C5 clock and registers as LK leaves them.
Step 2: reads the MT6360's registers (0x34) over I2C without writing anything to it, and every 10 s the charging state.

  python3 tools/a22-charge.py ~/dev/hakios          -> only checks
  python3 tools/a22-charge.py ~/dev/hakios apply    -> applies (saves *.chg.orig the first time)

Needs a22-audio.py applied first. Copies redwood_a22charge.c (next to this script) into place.
"""
import os, shutil, sys

XNU = "xnu-src/xnu-8796.121.2"
CHANGES = {
    XNU + "/bsd/conf/files": [
        ("bsd/dev/redwood_a22audio.c\tstandard\n",
         "bsd/dev/redwood_a22audio.c\tstandard\nbsd/dev/redwood_a22charge.c\tstandard\n"),
    ],
    XNU + "/bsd/sys/redwood_input.h": [
        ("void redwood_a22audio_init(void);",
         "void redwood_a22charge_init(void);      /* boot-arg a22chg_step=N: the A22's MT6360 charger */\n"
         "void redwood_a22audio_init(void);"),
    ],
    XNU + "/bsd/dev/redwood_input.c": [
        ("\tredwood_a22audio_init();\n", "\tredwood_a22audio_init();\n\tredwood_a22charge_init();\n"),
    ],
}
COPIES = [("redwood_a22charge.c", XNU + "/bsd/dev/redwood_a22charge.c")]


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    root = os.path.expanduser(sys.argv[1])
    do_apply = len(sys.argv) > 2 and sys.argv[2] in ("apply", "aplicar")
    here = os.path.dirname(os.path.abspath(__file__))
    for src, _ in COPIES:
        if not os.path.isfile(os.path.join(here, src)):
            raise SystemExit("%s is missing next to this script" % src)
    updated, missing = {}, 0
    for rel, changes in CHANGES.items():
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            print("MISSING    |", rel); missing += 1; continue
        text = open(path, encoding="utf-8").read()
        for old, new in changes:
            if new in text:
                print("was there  |", rel); continue
            n = text.count(old)
            if n != 1:
                print("NOT FOUND (%d times) |" % n, rel, "|", old.strip()[:60]); missing += 1; continue
            text = text.replace(old, new)
            print("changes    |", rel)
        updated[path] = text
    if missing:
        raise SystemExit("\n%d change(s) do not fit: touching nothing. Send me this output." % missing)
    if not do_apply:
        print("\nEverything fits. To apply it: python3 tools/a22-charge.py %s apply" % sys.argv[1]); return
    for path, text in updated.items():
        if not os.path.exists(path + ".chg.orig"):
            shutil.copy2(path, path + ".chg.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: taskpolicy -b ./xnu-build.sh -j4 -k, ./xl_x6826b build and a22chg_step=1")


if __name__ == "__main__":
    main()
