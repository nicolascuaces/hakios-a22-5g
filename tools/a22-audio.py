#!/usr/bin/env python3
"""
A22: audio. New driver bsd/dev/redwood_a22audio.c, boot-arg a22aud_step=N.
Step 1 (READ-ONLY): the SPM's AUDIO power domain and, in the MT6359P PMIC, the VAUD18 supply and the codec.
Step 2: TURNS ON the AUDIO domain (clocks, SPM, SRAM, bus protection) and reads the AFE registers.

  python3 tools/a22-audio.py ~/dev/hakios          -> only checks
  python3 tools/a22-audio.py ~/dev/hakios apply    -> applies (saves *.conn.orig the first time)

Needs a22-connsys.py and a22-wifi.py applied first. Copies redwood_a22audio.c (next to this script) into place.
"""
import os, shutil, sys

XNU = "xnu-src/xnu-8796.121.2"
CHANGES = {
    XNU + "/bsd/conf/files": [
        ("bsd/dev/redwood_a22wifi.c\tstandard\n",
         "bsd/dev/redwood_a22wifi.c\tstandard\nbsd/dev/redwood_a22audio.c\tstandard\n"),
    ],
    XNU + "/bsd/sys/redwood_input.h": [
        ("void redwood_a22keys_init(void);",
         "void redwood_a22audio_init(void);       /* boot-arg a22aud_step=N: the A22's audio (bsd/dev/redwood_a22audio.c) */\n"
         "void redwood_a22keys_init(void);"),
    ],
    XNU + "/bsd/dev/redwood_input.c": [
        ("\tredwood_a22connsys_init();\n", "\tredwood_a22connsys_init();\n\tredwood_a22audio_init();\n"),
    ],
}
COPIES = [("redwood_a22audio.c", XNU + "/bsd/dev/redwood_a22audio.c")]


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
        print("\nEverything fits. To apply it: python3 tools/a22-audio.py %s apply" % sys.argv[1]); return
    for path, text in updated.items():
        if not os.path.exists(path + ".conn.orig"):
            shutil.copy2(path, path + ".conn.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: ./xnu-build.sh -j8 -k, ./xl_x6826b build and a22aud_step=2")


if __name__ == "__main__":
    main()
