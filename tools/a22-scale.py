#!/usr/bin/env python3
"""
A22: keyboard too big / cut off. The loader (mtkloader) sets /chosen display-scale = 2 (inherited from the
Infinix, 720 px), but the screen iOS sees is the iPhone X's at 3x (1125 x 2436). The keyboard takes its scale
from there and is drawn at another size. This patch makes MiniIOMobileFramebuffer write display-scale = 3 (and
artwork-scale-factor = 3) when fbscale is not used, just as it already does with fbscale=2.

  python3 tools/a22-scale.py ~/dev/hakios          -> only checks
  python3 tools/a22-scale.py ~/dev/hakios apply    -> applies (saves *.conn.orig the first time)
"""
import os, shutil, sys

XNU = "xnu-src/xnu-8796.121.2"
OLD = "\tif (gFBScale != 0 && gFBScale != kFBDefaultScale) {\n"
NEW = ("\tif (gFBScale == 0 || gFBScale == kFBDefaultScale) {\n"
    "\t\t/* A22: the loader says display-scale 2 (the Infinix's); the screen iOS gets is the iPhone X's at 3x */\n"
    "\t\tstatic const char * const places3[][2] = { { \"/chosen\", \"display-scale\" }, { \"/product\", \"artwork-scale-factor\" } };\n"
    "\t\tuint32_t three = kFBDefaultScale;\n\n"
    "\t\tfor (unsigned i = 0; i < sizeof(places3) / sizeof(places3[0]); i++) {\n"
    "\t\t\tIORegistryEntry * node = IORegistryEntry::fromPath(places3[i][0], gIODTPlane);\n\n"
    "\t\t\tif (node != NULL) {\n"
    "\t\t\t\tnode->setProperty(places3[i][1], &three, sizeof(three));\n"
    "\t\t\t\tnode->release();\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\t\tIOLog(\"MiniIOMobileFramebuffer: display-scale set to 3 (A22)\\n\");\n"
    "\t}\n" + OLD)
CHANGES = {
    XNU + "/iokit/Kernel/MiniIOMobileFramebuffer.cpp": [(OLD, NEW)],
}
COPIES = []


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
        print("\nEverything fits. To apply it: python3 tools/a22-scale.py %s apply" % sys.argv[1]); return
    for path, text in updated.items():
        if not os.path.exists(path + ".conn.orig"):
            shutil.copy2(path, path + ".conn.orig")
        open(path, "w", encoding="utf-8").write(text)
    for src, dst in COPIES:
        shutil.copy2(os.path.join(here, src), os.path.join(root, dst))
        print("copied     |", dst)
    print("\nApplied. Now: ./xnu-build.sh -j4 -k and ./xl_x6826b build")


if __name__ == "__main__":
    main()
