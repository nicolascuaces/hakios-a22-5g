#!/usr/bin/env python3
"""
A22 sensors: ICM-40607 accelerometer (auto-rotation), STK33562 light/proximity, MMC5603 magnetometer.
bsd/dev/redwood_a22sensors.c, boot-arg a22sens=N (6 = accelerometer to iOS, 7 = also light/proximity into
kern.redwood.als; see the file's header for 1-5, the read-only bring-up steps).
  python3 tools/a22-sensors.py ~/dev/hakios          -> review only
  python3 tools/a22-sensors.py ~/dev/hakios apply    -> apply (the Spanish "aplicar" works too)
Needs a22-charge.py applied. Copies redwood_a22sensors.c (next to this script) into the XNU tree.
"""
import os, shutil, sys

XNU = "xnu-src/xnu-8796.121.2"
CHANGES = {
    XNU + "/bsd/conf/files": [
        ("bsd/dev/redwood_a22charge.c\tstandard\n",
         "bsd/dev/redwood_a22charge.c\tstandard\nbsd/dev/redwood_a22sensors.c\tstandard\n"),
    ],
    XNU + "/bsd/sys/redwood_input.h": [
        ("void redwood_a22charge_init(void);",
         "void redwood_a22sensors_init(void);      /* boot-arg a22sens=N: the A22's sensors */\n"
         "void redwood_a22charge_init(void);"),
    ],
    XNU + "/bsd/dev/redwood_scp.c": [
        ("\tchar text[64] = \"none\";\n\n\tif (scp_fifo != 0) {",
         "\tchar text[64] = \"none\";\n\n\tif (scp_fifo == 0 && redwood_ext_accel[3] != 0) {\n"
         "\t\tsnprintf(text, sizeof(text), \"%d %d %d %d\", redwood_ext_accel[0], redwood_ext_accel[1], redwood_ext_accel[2],\n"
         "\t\t    redwood_ext_accel[3]);   /* the A22's ICM-40607 over SPI (redwood_a22sensors.c, a22sens=6) */\n"
         "\t} else if (scp_fifo != 0) {"),
        ("static int\naccel_sample(", "volatile int32_t redwood_ext_accel[4];\n\nstatic int\naccel_sample("),
    ],
    XNU + "/bsd/dev/redwood_input.c": [
        ("\tredwood_a22charge_init();\n", "\tredwood_a22charge_init();\n\tredwood_a22sensors_init();\n"),
    ],
}
COPIES = [("redwood_a22sensors.c", XNU + "/bsd/dev/redwood_a22sensors.c")]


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
                print("already in |", rel); continue
            n = text.count(old)
            if n != 1:
                print("NOT FOUND (%d times) |" % n, rel, "|", old.strip()[:60]); missing += 1; continue
            text = text.replace(old, new)
            print("changes    |", rel)
        updated[path] = text
    if missing:
        raise SystemExit("\n%d change(s) do not fit: nothing touched. Send this output." % missing)
    if not do_apply:
        print("\nEverything fits. To apply: python3 tools/a22-sensors.py %s apply" % sys.argv[1]); return
    for path, text in updated.items():
        if not os.path.exists(path + ".sens2.orig"):
            shutil.copy2(path, path + ".sens2.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: ./xnu-build.sh -j4 -k, ./xl_x6826b build, and boot with a22sens=6")


if __name__ == "__main__":
    main()
