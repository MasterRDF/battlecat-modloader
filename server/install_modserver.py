#!/usr/bin/env python3
"""Adds mod support to a BattleCat server (the BattleCat-Server repository), so that the mod loader (version.dll)
of players who join knows which mods to use.

  python install_modserver.py <server repository> [--mode vanilla|modded|local] [--mods <folder>] [--publish <folder>]
  python install_modserver.py <server repository> --check     only tell what is installed

It does three things, and running it again changes nothing that is already in place:
  1. copies modloader_route.js into server/backend/src/
  2. hooks it into server/backend/src/router.js: an import, the module made once, and one line at the top of the
     request handler (it answers /modloader/... and leaves every other request to the server)
  3. writes server.ini's [Mods] settings: ModsMode, ModsFolder, PublishFolder (the options given; the others stay;
     not "Mode": BattleCat's settings reader ignores sections and would take it for [Server] Mode)

The modes (see modloader_route.js): Vanilla (no mod list), Modded (the list publish_mods.py publishes), Local (the
list of your own PC's mods folder, for your local server). Restart the server afterwards: its backend reads the
module and server.ini at start. An older hand-made /modloader/ route in router.js is reported, not removed: take it
out by hand (the new hook answers first, so it is no longer reached)."""
import argparse
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MODULE = "modloader_route.js"
MARK = "// [modloader]"
IMPORT = f'import {{ createModloader }} from "./{MODULE[:-3]}.js";  {MARK}'
MAKE = f'  const modloader = createModloader({{ logger }});  {MARK} mod lists for the mod loader, server.ini [Mods]'
HOOK = f'    if (modloader.handle(request, response, url)) return;  {MARK}'


def read(path):
    with open(path, "rb") as f:
        raw = f.read()
    text = raw.decode("utf-8")
    return text, ("\r\n" if b"\r\n" in raw else "\n")


def write(path, text, newline):
    backup = path + ".before-modserver"  # the file as it was before the first change, kept once
    if not os.path.exists(backup): shutil.copyfile(path, backup)
    with open(path, "wb") as f:
        f.write(text.replace("\r\n", "\n").replace("\n", newline).encode("utf-8"))


def patch_router(path, check):
    text, newline = read(path)
    lines = text.replace("\r\n", "\n").split("\n")
    done = []
    if not any(MARK in line and "import" in line for line in lines):
        last_import = max(i for i, line in enumerate(lines) if line.startswith("import "))
        lines.insert(last_import + 1, IMPORT)
        done.append("import")
    if not any(MARK in line and "createModloader(" in line for line in lines):
        at = next((i for i, line in enumerate(lines) if re.match(r"export function createRequestHandler\b", line)), None)
        if at is None: raise SystemExit(f"{path}: no 'export function createRequestHandler' to hook into")
        lines.insert(at + 1, MAKE)
        done.append("module")
    if not any(MARK in line and "modloader.handle(" in line for line in lines):
        # First thing once the request's URL is parsed: in handleRequest, before its fields and logging.
        at = next((i for i, line in enumerate(lines) if line.strip() == "const fields = { requestId, method, path: url.pathname };"), None)
        if at is None: raise SystemExit(f"{path}: the request handler's URL parsing was not found; hook it by hand: {HOOK.strip()}")
        lines.insert(at, HOOK)
        done.append("hook")
    old = [i + 1 for i, line in enumerate(lines) if "/modloader/" in line and MARK not in line and "startsWith" in line]
    if old: print(f"  note: {path} still has an older /modloader/ route (line {', '.join(map(str, old))}); it is no longer reached")
    if done and not check: write(path, "\n".join(lines), newline)
    return done


def patch_ini(path, values, check):
    text, newline = read(path)
    lines = text.replace("\r\n", "\n").split("\n")
    start = next((i for i, line in enumerate(lines) if line.strip().lower() == "[mods]"), None)
    if start is None:
        lines += ["", "[Mods]"]
        start = len(lines) - 1
    end = next((i for i in range(start + 1, len(lines)) if lines[i].strip().startswith("[")), len(lines))
    while end > start + 1 and not lines[end - 1].strip(): end -= 1
    notes = {
        "ModsMode": ["; What this server tells the mod loader of players who join: Vanilla (no mods), Modded (the mod list",
                 "; publish_mods.py publishes in PublishFolder) or Local (your own PC's mods folder, ModsFolder, as its",
                 "; local_list.txt turns them on and off; for a local server only)."],
        "PublishFolder": ["; Modded: the folder publish_mods.py writes (index.txt, objects, seeds), served at /modloader/."],
        "ModsFolder": ["; The mods folder whose mods' server parts change this server's data (and, for Local, the mods)."],
    }
    changed = []
    for key, value in values.items():
        if value is None: continue
        at = next((i for i in range(start + 1, end) if re.match(rf"\s*{key}\s*=", lines[i], re.I)), None)
        if at is not None:
            if lines[at].split("=", 1)[1].strip() != value:
                lines[at] = f"{key}={value}"; changed.append(f"{key}={value}")
        else:
            lines[end:end] = notes[key] + [f"{key}={value}"]
            end += len(notes[key]) + 1
            changed.append(f"{key}={value} (new)")
    if changed and not check: write(path, "\n".join(lines), newline)
    return changed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("repository")
    parser.add_argument("--mode", choices=["vanilla", "modded", "local"])
    parser.add_argument("--mods", help="ModsFolder")
    parser.add_argument("--publish", help="PublishFolder")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    server = os.path.join(args.repository, "server")
    router = os.path.join(server, "backend", "src", "router.js")
    ini = os.path.join(server, "server.ini")
    for path in (router, ini):
        if not os.path.isfile(path): raise SystemExit(f"not a BattleCat server repository: {path} is missing")
    target = os.path.join(server, "backend", "src", MODULE)
    same = os.path.isfile(target) and open(target, "rb").read() == open(os.path.join(HERE, MODULE), "rb").read()
    if not same and not args.check: shutil.copyfile(os.path.join(HERE, MODULE), target)
    print(f"{MODULE}: {'in place' if same else ('would be copied' if args.check else 'copied')}")
    done = patch_router(router, args.check)
    print(f"router.js: {('would add ' if args.check else 'added ') + ', '.join(done) if done else 'hooked already'}")
    mode = args.mode.capitalize() if args.mode else None
    changed = patch_ini(ini, {"ModsMode": mode, "ModsFolder": args.mods, "PublishFolder": args.publish}, args.check)
    print(f"server.ini [Mods]: {('would set ' if args.check else 'set ') + ', '.join(changed) if changed else 'unchanged'}")
    if (not same or done or changed) and not args.check: print("Restart the server for this to take effect.")


if __name__ == "__main__":
    main()
