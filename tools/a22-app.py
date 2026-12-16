#!/usr/bin/env python3
"""Applications (IPA/TIPA) for HakiOS that cost no RAM and no speed: they are baked into /Applications of the system
image (flash, read-only). /private/var is RAM and its copy in flash is 256 MiB: nothing is installed there.

  python3 tools/a22-app.py ~/dev/hakios add  App.ipa [--keep-ext] [--keep-watch] [--name Name]
  python3 tools/a22-app.py ~/dev/hakios list
  python3 tools/a22-app.py ~/dev/hakios remove Name.app
  python3 tools/a22-app.py ~/dev/hakios check App.ipa      (review only, copies nothing)

add: unpacks the IPA, refuses what cannot run (FairPlay-encrypted, no arm64, minimum iOS above 16.5), removes what only
takes space (Watch, .appex extensions unless --keep-ext, _CodeSignature, SC_Info), thins to arm64 when `lipo` is there,
and signs with `ldid -S` (or, without ldid, macOS's `codesign`) KEEPING the original entitlements (a .tipa carries
TrollStore's: they are kept as well). The .app goes into userland/extra-apps/ (git-ignored), which build.sh copies
into /Applications. Then only the system image has to be made again:
  SYSTEM=1 <your usual userland variables> ./userland/build.sh
Only applications you have the right to use, decrypted by yourself; none is shipped here.
"""
import os, plistlib, shutil, struct, subprocess, sys, tempfile, zipfile

MAX_OS = (16, 5)
BIG = 150 * 1024 * 1024

def macho_info(path):
    """(architectures, highest cryptid) of a Mach-O or fat file; None when it is not Mach-O."""
    with open(path, "rb") as f:
        head = f.read(8)
        if len(head) < 8:
            return None
        magic = struct.unpack(">I", head[:4])[0]
        slices = []
        if magic in (0xCAFEBABE, 0xCAFEBABF):
            n = struct.unpack(">I", head[4:8])[0]
            if n > 20:
                return None
            for _ in range(n):
                if magic == 0xCAFEBABE:
                    cpu, sub, off, size, _al = struct.unpack(">iiIII", f.read(20))
                else:
                    cpu, sub, off, size, _al, _r = struct.unpack(">iiQQII", f.read(32))
                slices.append((cpu, off))
        elif head[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe"):
            cpu = struct.unpack("<i", head[4:8])[0]
            slices.append((cpu, 0))
        else:
            return None
        archs, crypt = [], 0
        for cpu, off in slices:
            archs.append({0x0100000C: "arm64", 12: "arm", 0x01000007: "x86_64"}.get(cpu, hex(cpu)))
            f.seek(off)
            h = f.read(32)
            if h[:4] != b"\xcf\xfa\xed\xfe":
                continue
            ncmds = struct.unpack("<I", h[16:20])[0]
            for _ in range(min(ncmds, 400)):
                pos = f.tell()
                c = f.read(8)
                if len(c) < 8:
                    break
                cmd, size = struct.unpack("<II", c)
                if cmd == 0x2C:                       # LC_ENCRYPTION_INFO_64
                    body = f.read(16)
                    crypt = max(crypt, struct.unpack("<I", body[8:12])[0])
                f.seek(pos + size)
        return archs, crypt

def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)

def find_app(root):
    pay = os.path.join(root, "Payload")
    for n in sorted(os.listdir(pay)) if os.path.isdir(pay) else []:
        if n.endswith(".app"):
            return os.path.join(pay, n)
    sys.exit("no Payload/*.app: that file is not an IPA")

def vtuple(s):
    return tuple(int(x) for x in (s.split(".") + ["0", "0"])[:2] if x.isdigit())

def size_of(p):
    return sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(p) for f in fs)

def walk_macho(app):
    for d, _, fs in os.walk(app):
        for f in fs:
            p = os.path.join(d, f)
            if os.path.islink(p) or os.path.getsize(p) < 4096:
                continue
            try:
                info = macho_info(p)
            except Exception:
                info = None
            if info:
                yield p, info

def check(app):
    """lists of (fatal) problems and warnings."""
    bad, warn = [], []
    plist = plistlib.load(open(os.path.join(app, "Info.plist"), "rb"))
    mos = plist.get("MinimumOSVersion", "0")
    if vtuple(mos) > MAX_OS:
        bad.append("wants iOS %s or later and HakiOS is 16.5" % mos)
    exe = plist.get("CFBundleExecutable")
    if not exe or not os.path.isfile(os.path.join(app, exe)):
        bad.append("the executable %r is not there" % exe)
    for p, (archs, crypt) in walk_macho(app):
        rel = os.path.relpath(p, app)
        if crypt:
            bad.append("%s is ENCRYPTED (FairPlay, cryptid=%d): a decrypted IPA is needed" % (rel, crypt))
        elif "arm64" not in archs and "x86_64" not in archs and "arm" in archs:
            warn.append("%s has armv7 only: it does not run on arm64" % rel)
    if size_of(app) > BIG:
        warn.append("%d MB: every MB goes into the system image" % (size_of(app) >> 20))
    return plist, bad, warn

def slim(app, keep_ext, keep_watch):
    freed = 0
    for rel in ("Watch", "WatchKit", "_CodeSignature", "SC_Info", "embedded.mobileprovision"):
        p = os.path.join(app, rel)
        if rel == "Watch" and keep_watch:
            continue
        if os.path.exists(p):
            freed += size_of(p) if os.path.isdir(p) else os.path.getsize(p)
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    if not keep_ext:
        for d, ds, _ in os.walk(app):
            for x in list(ds):
                if x.endswith(".appex"):
                    p = os.path.join(d, x)
                    freed += size_of(p); shutil.rmtree(p); ds.remove(x)
    return freed

def thin(app):
    lipo = shutil.which("lipo")
    if not lipo:
        return 0, "no lipo: left fat"
    saved = 0
    for p, (archs, _) in walk_macho(app):
        if len(archs) > 1 and "arm64" in archs:
            before = os.path.getsize(p)
            tmp = p + ".thin"
            if run([lipo, "-thin", "arm64", p, "-output", tmp]).returncode == 0:
                os.replace(tmp, p)
                saved += before - os.path.getsize(p)
    return saved, ""

def sign(app):
    """ldid when there is one; otherwise macOS's codesign (ad hoc), as tools/ldid-codesign.sh does in build.sh."""
    ldid = os.environ.get("LDID") or shutil.which("ldid")
    if ldid and os.path.basename(ldid) == "ldid-codesign.sh":
        ldid = None                                   # that shim cannot read entitlements: codesign itself is used
    cs = "/usr/bin/codesign"
    if not ldid and not os.path.exists(cs):
        return "NEITHER ldid NOR codesign: not signed"
    n = 0
    for p, (archs, _) in sorted(walk_macho(app), key=lambda t: -len(t[0])):     # the deepest first
        if ldid:
            ents = run([ldid, "-e", p]).stdout
            ok = False
            if ents.strip().startswith("<?xml"):
                fd, tf = tempfile.mkstemp(suffix=".xml"); os.write(fd, ents.encode()); os.close(fd)
                ok = run([ldid, "-S" + tf, p]).returncode == 0; os.remove(tf)
            else:
                ok = run([ldid, "-S", p]).returncode == 0
        else:
            ents = run([cs, "-d", "--entitlements", ":-", p]).stdout
            cmd = [cs, "-f", "-s", "-"]
            tf = None
            if ents.strip().startswith("<?xml"):
                fd, tf = tempfile.mkstemp(suffix=".xml"); os.write(fd, ents.encode()); os.close(fd)
                cmd += ["--entitlements", tf, "--generate-entitlement-der"]
            ok = run(cmd + [p]).returncode == 0
            if tf:
                os.remove(tf)
        n += ok
    return "%d binaries signed with %s, original entitlements kept" % (n, "ldid" if ldid else "macOS codesign")

def fix_modes(app):
    """zipfile does not keep the execute bit: without it the kernel answers EACCES when the app is launched (Permission denied)."""
    n = 0
    for d, ds, fs in os.walk(app):
        for x in ds:
            os.chmod(os.path.join(d, x), 0o755)
        for f in fs:
            p = os.path.join(d, f)
            if os.path.islink(p):
                continue
            try:
                is_macho = macho_info(p) is not None if os.path.getsize(p) >= 8 else False
            except Exception:
                is_macho = False
            os.chmod(p, 0o755 if is_macho else 0o644)
            n += is_macho
    os.chmod(app, 0o755)
    return n

def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    root, cmd = os.path.expanduser(sys.argv[1]), sys.argv[2]
    dest = os.path.join(root, "userland", "extra-apps")
    args = sys.argv[3:]
    opts = {a for a in args if a.startswith("--")}
    name = None
    if "--name" in args:
        name = args[args.index("--name") + 1]
    pos = [a for a in args if not a.startswith("--") and a != name]
    if cmd == "list":
        for n in sorted(os.listdir(dest)) if os.path.isdir(dest) else []:
            print("%7.1f MB  %s" % (size_of(os.path.join(dest, n)) / 1048576, n))
        return
    if cmd == "remove":
        p = os.path.join(dest, pos[0])
        if not os.path.isdir(p):
            sys.exit("%s does not exist" % p)
        shutil.rmtree(p); print("removed; make the system image again (SYSTEM=1 ...)"); return
    if cmd not in ("add", "check") or not pos:
        sys.exit(__doc__)
    src = os.path.expanduser(pos[0])
    tmp = tempfile.mkdtemp(prefix="a22app-")
    try:
        with zipfile.ZipFile(src) as z:
            for m in z.namelist():
                if os.path.normpath(m).startswith(("..", "/")):
                    sys.exit("unsafe path in the zip: %s" % m)
            z.extractall(tmp)
        app = find_app(tmp)
        plist, bad, warn = check(app)
        print("%s  %s %s  (minimum iOS %s, %d MB)" % (os.path.basename(app), plist.get("CFBundleIdentifier"),
              plist.get("CFBundleShortVersionString"), plist.get("MinimumOSVersion"), size_of(app) >> 20))
        for w in warn: print("  warning:", w)
        for b in bad: print("  WILL NOT RUN:", b)
        if bad:
            sys.exit(1)
        if cmd == "check":
            print("  looks installable"); return
        freed = slim(app, "--keep-ext" in opts, "--keep-watch" in opts)
        saved, note = thin(app)
        print("  removed %d MB (Watch/extensions/signatures); thinned %d MB %s" % (freed >> 20, saved >> 20, note))
        print("  " + sign(app))
        print("  modes: %d binaries executable (0755), the rest 0644" % fix_modes(app))
        target = os.path.join(dest, name or os.path.basename(app))
        os.makedirs(dest, exist_ok=True)
        if os.path.exists(target):
            shutil.rmtree(target)
        shutil.copytree(app, target, symlinks=True)
        print("  -> %s (%d MB)" % (target, size_of(target) >> 20))
        print("Now make the system image again: SYSTEM=1 <usual variables> ./userland/build.sh, then write it and boot.")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
