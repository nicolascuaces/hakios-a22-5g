#!/usr/bin/env python3
"""
A22: HakiOS's saved Wi-Fi networks (fw-wifi/network, which userland/build.sh copies to root/fw/network).
The driver (redwood_a22wifi.c) joins the FIRST one in the list that it hears at boot; boot-arg wifi_net=N forces number N.
Passwords are never shown and never end up in the shell history.

  python3 tools/a22-networks.py ~/dev/hakios list          -> the networks, numbered (the N of wifi_net=N)
  python3 tools/a22-networks.py ~/dev/hakios add           -> asks for a name and a password (empty = open network)
  python3 tools/a22-networks.py ~/dev/hakios remove N      -> deletes network N
  python3 tools/a22-networks.py ~/dev/hakios first N       -> puts network N first (the preferred one)
  python3 tools/a22-networks.py ~/dev/hakios install       -> copies redwood_a22wifi.c (next to this script) into XNU

(The old Spanish commands still work: lista, agregar, quitar, primero, instalar, forzar.)

File format (the usual one, repeated): name, password, name, password... At most 8 networks.
"""
import getpass, hashlib, os, shutil, string, sys, tempfile

XNU = "xnu-src/xnu-8796.121.2"
NETWORK_FILE = "fw-wifi/network"
DRIVER = "redwood_a22wifi.c"
DEST = XNU + "/bsd/dev/redwood_a22wifi.c"
MAX_NETWORKS = 8
# sha256 of the previous redwood_a22wifi.c (step 13, before the list): only that one is replaced without asking
PREVIOUS_SHA256 = "1d2591eea16c9029e06587fd9c6d47426079542e7aaface9a33a32b1f835b874"

# English command -> the old Spanish one it replaces
ALIASES = {"lista": "list", "agregar": "add", "quitar": "remove", "primero": "first", "instalar": "install"}


def read_networks(path):
    """Reads the file the way the driver does: skips empty lines where a name goes, strips the \\r."""
    if not os.path.isfile(path):
        return []
    lines = open(path, "rb").read().split(b"\n")
    networks, i = [], 0
    while i < len(lines):
        name = lines[i].rstrip(b"\r"); i += 1
        if not name:
            continue
        password = lines[i].rstrip(b"\r") if i < len(lines) else b""; i += 1
        networks.append((name, password))
    return networks


def write_networks(path, networks):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    data = b"".join(n + b"\n" + c + b"\n" for n, c in networks)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".network.")
    try:
        os.fchmod(fd, 0o600)
        os.write(fd, data)
        os.close(fd)
        os.replace(tmp, path)
    except BaseException:
        os.unlink(tmp)
        raise
    os.chmod(path, 0o600)


def show(networks):
    if not networks:
        print("There are no saved networks (the driver joins nothing at boot; pick one in Settings).")
        return
    for n, (name, password) in enumerate(networks, 1):
        kind = "open" if not password else "WPA2, with password"
        print("  %d. %-32s %s%s" % (n, name.decode("utf-8", "replace"), kind, "  <- preferred" if n == 1 else ""))
    print("\nAt boot it joins the first one it hears. To force one: wifi_net=N in XNU_ARGS.")


def password_problem(c):
    if c == "":
        return None
    if any(ch not in string.printable or ch in "\r\n\t\x0b\x0c" for ch in c):
        return "printable ASCII characters only"
    if len(c) == 64 and all(ch in string.hexdigits for ch in c):
        return None
    if not 8 <= len(c) <= 63:
        return "WPA2 needs 8 to 63 characters (it has %d)" % len(c)
    return None


def add(path, networks):
    if len(networks) >= MAX_NETWORKS:
        raise SystemExit("There are already %d networks (the maximum). Remove one with: remove N" % MAX_NETWORKS)
    name = input("Network name (exactly as is, with capitals and spaces): ")
    nb = name.encode("utf-8")
    if not 1 <= len(nb) <= 32 or "\n" in name or "\r" in name:
        raise SystemExit("The name must be 1 to 32 bytes long.")
    password = getpass.getpass("Password (not shown; empty Enter = open network): ")
    error = password_problem(password)
    if error:
        raise SystemExit("Invalid password: %s. Nothing was saved." % error)
    if password:
        if getpass.getpass("Repeat the password: ") != password:
            raise SystemExit("They do not match. Nothing was saved.")
    elif input("OPEN network (no password). Sure? [y/N] ").strip().lower() not in ("y", "s"):
        raise SystemExit("Nothing was saved.")
    cb = password.encode("ascii")
    for i, (n, _) in enumerate(networks):
        if n == nb:
            networks[i] = (nb, cb)
            write_networks(path, networks)
            print("Updated the password of network %d." % (i + 1))
            return networks
    networks.append((nb, cb))
    write_networks(path, networks)
    print("Added as network %d." % len(networks))
    return networks


def index_of(networks, arg):
    try:
        n = int(arg)
    except ValueError:
        n = 0
    if not 1 <= n <= len(networks):
        raise SystemExit("N must go from 1 to %d (see: list)." % len(networks))
    return n - 1


def install(root):
    here = os.path.dirname(os.path.abspath(__file__))
    src, dst = os.path.join(here, DRIVER), os.path.join(root, DEST)
    if not os.path.isfile(src):
        raise SystemExit("%s is missing next to this script." % DRIVER)
    if "wf_saved_read" not in open(src, encoding="utf-8").read():
        raise SystemExit("The %s next to this script is the old one (it has no list). Download it again." % DRIVER)
    if not os.path.isfile(dst):
        raise SystemExit("%s does not exist: apply tools/a22-wifi.py first." % DEST)
    current = hashlib.sha256(open(dst, "rb").read()).hexdigest()
    new = hashlib.sha256(open(src, "rb").read()).hexdigest()
    if current == new:
        print("was there  |", DEST); return
    if current != PREVIOUS_SHA256 and not ({"force", "forzar"} & set(sys.argv[3:])):
        raise SystemExit("Your %s is not the one I expect (did you change it afterwards?). Touching nothing.\n"
                         "Send me that file, or use: install force (saves a .networks.orig copy)." % DEST)
    if not os.path.exists(dst + ".networks.orig") and not os.path.exists(dst + ".redes.orig"):   # .redes.orig: older copies
        shutil.copy2(dst, dst + ".networks.orig")
    shutil.copy2(src, dst)
    print("copied     |", DEST, "(the previous one kept in .networks.orig)")
    print("\nNow the kernel:  nice -n 10 ./xnu-build.sh -j2 -k")


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    root = os.path.expanduser(sys.argv[1])
    command = ALIASES.get(sys.argv[2], sys.argv[2])
    if not os.path.isdir(os.path.join(root, "userland")):
        raise SystemExit("%s does not look like the hakios tree (userland/ is missing)." % root)
    if command == "install":
        return install(root)
    path = os.path.join(root, NETWORK_FILE)
    networks = read_networks(path)
    if command == "list":
        pass
    elif command == "add":
        networks = add(path, networks)
    elif command in ("remove", "first"):
        if len(sys.argv) < 4:
            raise SystemExit("N is missing: %s N" % command)
        i = index_of(networks, sys.argv[3])
        net = networks.pop(i)
        if command == "first":
            networks.insert(0, net)
        write_networks(path, networks)
        print("Done.")
    else:
        raise SystemExit(__doc__)
    print()
    show(networks)
    if command != "list":
        print("\nFor the phone to see the change: userland/build.sh (your usual recipe) and ./xl_x6826b build.")


if __name__ == "__main__":
    main()
