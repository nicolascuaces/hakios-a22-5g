#!/usr/bin/env python3
"""
A22: the buttons in iOS (volume up from the SoC's keypad, power and volume down from the MT6359P
PMIC). New driver in XNU (bsd/dev/redwood_a22keys.c, boot-arg buttons=3).

  python3 a22-keys.py ~/dev/hakios          -> only checks
  python3 a22-keys.py ~/dev/hakios apply    -> applies (saves *.keys.orig the first time)

Needs himax-touch.py applied first. Copies redwood_a22keys.c (next to this script) into place.
"""
import os
import shutil
import sys

XNU = "xnu-src/xnu-8796.121.2"

CHANGES = {
    XNU + "/bsd/conf/files": [
        ("bsd/dev/redwood_himax.c\tstandard\n",
         "bsd/dev/redwood_himax.c\tstandard\nbsd/dev/redwood_a22keys.c\tstandard\n"),
    ],
    XNU + "/bsd/sys/redwood_input.h": [
        ("void redwood_mtkkeys_init(void);",
         "void redwood_a22keys_init(void);        /* boot-arg buttons=3: the A22's buttons */\n"
         "void redwood_mtkkeys_init(void);"),
    ],
    XNU + "/bsd/dev/redwood_input.c": [
        ("\tredwood_mtkkeys_init();\n", "\tredwood_mtkkeys_init();\n\tredwood_a22keys_init();\n"),
    ],
}

COPIES = [("redwood_a22keys.c", XNU + "/bsd/dev/redwood_a22keys.c")]


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    root = os.path.expanduser(sys.argv[1])
    do_apply = len(sys.argv) > 2 and sys.argv[2] in ("apply", "aplicar")
    here = os.path.dirname(os.path.abspath(__file__))
    for src, _ in COPIES:
        if not os.path.isfile(os.path.join(here, src)):
            raise SystemExit("%s is missing next to this script" % src)
    updated = {}
    missing = 0
    for rel, changes in CHANGES.items():
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            print("MISSING    |", rel)
            missing += 1
            continue
        text = open(path, encoding="utf-8").read()
        for old, new in changes:
            if new in text:
                print("was there  |", rel, "|", new.strip().splitlines()[0][:60])
                continue
            n = text.count(old)
            if n != 1:
                print("NOT FOUND (%d times) |" % n, rel, "|", old.strip().splitlines()[0][:60])
                missing += 1
                continue
            text = text.replace(old, new)
            print("changes    |", rel, "|", new.strip().splitlines()[0][:60])
        updated[path] = text
    if missing:
        raise SystemExit("\n%d change(s) do not fit: touching nothing. Send me this output." % missing)
    if not do_apply:
        print("\nEverything fits. To apply it: python3 a22-keys.py %s apply" % sys.argv[1])
        return
    for path, text in updated.items():
        if not os.path.exists(path + ".keys.orig"):
            shutil.copy2(path, path + ".keys.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: ./xnu-build.sh -j8 -k, ./xl_x6826b build and XNU_ARGS with buttons=3 keylog=1")


if __name__ == "__main__":
    main()
