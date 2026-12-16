#!/usr/bin/env python3
"""
A22: Wi-Fi step 8. New gen4m driver bsd/dev/redwood_a22wifi.c (adapted from the Infinix's
redwood_mtkwifi.c), called by redwood_a22connsys.c after "WMT IS UP" with a22conn_step>=8.
Also makes userland/build.sh copy WIFI_RAM_CODE_soc2_2_* into root/fw.

  python3 tools/a22-wifi.py ~/dev/hakios          -> only checks
  python3 tools/a22-wifi.py ~/dev/hakios apply    -> applies (saves *.conn.orig the first time)

Copies redwood_a22wifi.c and redwood_a22connsys.c (next to this script) into place.
"""
import os, shutil, sys

XNU = "xnu-src/xnu-8796.121.2"
CHANGES = {
    XNU + "/bsd/conf/files": [
        ("bsd/dev/redwood_a22connsys.c\tstandard\n",
         "bsd/dev/redwood_a22connsys.c\tstandard\nbsd/dev/redwood_a22wifi.c\tstandard\n"),
    ],
    "userland/build.sh": [
        ("\tcp ../xnu-deps/build/connsys-fw/firmware/soc2_2_* root/fw/\n",
         "\tcp ../xnu-deps/build/connsys-fw/firmware/soc2_2_* root/fw/\n"
         "\tcp ../xnu-deps/build/connsys-fw/firmware/WIFI_RAM_CODE_soc2_2_* root/fw/\n"),
    ],
}
COPIES = [("redwood_a22wifi.c", XNU + "/bsd/dev/redwood_a22wifi.c"),
          ("redwood_a22connsys.c", XNU + "/bsd/dev/redwood_a22connsys.c")]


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
        print("\nEverything fits. To apply it: python3 tools/a22-wifi.py %s apply" % sys.argv[1]); return
    for path, text in updated.items():
        if not os.path.exists(path + ".conn.orig"):
            shutil.copy2(path, path + ".conn.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: userland/build.sh, ./xnu-build.sh -j8 -k, ./xl_x6826b build and a22conn_step=9")


if __name__ == "__main__":
    main()
