#!/usr/bin/env python3
"""Merges the mods' server data over a stock BattleCat server's data files, for a server that cannot merge mods
itself (the stock server reads only its own data folder). The result is written below --out; copying it over the
server's data folder and restarting the server puts it live.

  python3 merge_mods.py <server repository> <mods folder> --out <folder> [path ...]

What a mod changes on the server is in <mods>/<mod>/server/<path below the data folder>. Every such JSON file is
merged over the server's own file of that path, taken pristine from the repository's git HEAD (or, without git,
from its data folder), in mod-folder-name order, so a later mod wins:
  - an object is merged key by key; null removes a key; anything else replaces what was there
  - a list of named things (every entry an object with a text "name", else a text "id", else a whole number
    "faction") is merged entry by entry: an entry with the same key is merged into, a new one added at the end
  - {"$add": [...]} in place of a list adds each value the list does not have yet
  - in a folder of one file per thing (such as content/abilities), a file of a new name adds a thing
Paths given after the folders limit the merge to those paths. A mod that <mods>/local_list.txt turns off
("off <folder>") is left out. A file at a path the server has no file or folder for is reported and skipped: the
server would not read it.

Check before going live (the server loads the data as it would, then plays a short bot match):
  XD_DATA_DIR=<a copy of data with --out over it> <repo>/build/cargo/release/battlecat-gameserver simulate arena tdm --max-minutes 2
"""
import argparse
import json
import os
import subprocess
import sys


def told_apart_by(base, change):
    both = base + change
    for key, fits in (("name", lambda v: isinstance(v, str)), ("id", lambda v: isinstance(v, str)),
                      ("faction", lambda v: isinstance(v, int) and not isinstance(v, bool))):
        if all(isinstance(e, dict) and key in e and fits(e[key]) for e in both):
            return key
    return None


def merge(base, change):
    """The merged value (the patched server's mods.rs `merge`)."""
    if isinstance(base, dict) and isinstance(change, dict):
        for key, value in change.items():
            if value is None:
                base.pop(key, None)
            elif key in base:
                base[key] = merge(base[key], value)
            else:
                base[key] = value
        return base
    if isinstance(base, list) and isinstance(change, list) and change and told_apart_by(base, change):
        key = told_apart_by(base, change)
        for entry in change:
            for at, existing in enumerate(base):
                if existing[key] == entry[key]:
                    base[at] = merge(existing, entry)
                    break
            else:
                base.append(entry)
        return base
    if isinstance(base, list) and isinstance(change, dict) and len(change) == 1 and isinstance(change.get("$add"), list):
        for value in change["$add"]:
            if value not in base:
                base.append(value)
        return base
    return change


def lines_format(value):
    """The layout of files that keep one entry of each second-level object on a line."""
    if not isinstance(value, dict): return None
    out = ["{"]
    items = list(value.items())
    for at, (key, inner) in enumerate(items):
        comma = "," if at + 1 < len(items) else ""
        if isinstance(inner, dict) and inner and all(isinstance(v, (dict, list)) for v in inner.values()):
            out.append(f"  {json.dumps(key)}: {{")
            entries = list(inner.items())
            for n, (k, v) in enumerate(entries):
                out.append(f"    {json.dumps(k)}: {json.dumps(v, ensure_ascii=False)}" + ("," if n + 1 < len(entries) else ""))
            out.append("  }" + comma)
        else:
            out.append(f"  {json.dumps(key)}: {json.dumps(inner, ensure_ascii=False)}{comma}")
    out.append("}")
    return "\n".join(out) + "\n"


def indent_format(value):
    return json.dumps(value, indent=2, ensure_ascii=False) + "\n"


def turned_off(mods):
    try:
        text = open(os.path.join(mods, "local_list.txt"), encoding="utf-8-sig").read()
    except OSError:
        return set()
    out = set()
    for line in text.splitlines():
        words = line.strip().split(None, 1)
        if len(words) == 2 and words[0].lower() == "off":
            out.add(words[1].strip().lower())
    return out


def pristine(repo, relative):
    """The server's own file of a data path, as text, or None when it has none."""
    done = subprocess.run(["git", "-C", repo, "show", f"HEAD:data/{relative}"], capture_output=True)
    if done.returncode == 0:
        return done.stdout.decode("utf-8")
    path = os.path.join(repo, "data", *relative.split("/"))
    if os.path.isfile(path) and not os.path.isdir(os.path.join(repo, ".git")):
        return open(path, encoding="utf-8").read()
    return None


def is_folder(repo, relative):
    folder = relative.rsplit("/", 1)[0] if "/" in relative else ""
    if not folder: return False
    done = subprocess.run(["git", "-C", repo, "cat-file", "-t", f"HEAD:data/{folder}"], capture_output=True)
    return (done.returncode == 0 and done.stdout.strip() == b"tree") or os.path.isdir(os.path.join(repo, "data", *folder.split("/")))


def mod_files(mods):
    """{data path: [(mod, file), ...]} for every JSON file of every mod that is on, in the order they apply."""
    off = turned_off(mods)
    found = {}
    for mod in sorted(os.listdir(mods)):
        root = os.path.join(mods, mod, "server")
        if mod.startswith(".") or mod.lower() in off or not os.path.isdir(root):
            continue
        for folder, _, names in os.walk(root):
            for name in sorted(names):
                if name.lower().endswith(".json"):
                    path = os.path.join(folder, name)
                    found.setdefault(os.path.relpath(path, root).replace(os.sep, "/"), []).append((mod, path))
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("repo")
    parser.add_argument("mods")
    parser.add_argument("paths", nargs="*")
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    files = mod_files(args.mods)
    report = {}
    for relative in sorted(args.paths or files):
        changes = files.get(relative, [])
        text = pristine(args.repo, relative)
        if text is None and not is_folder(args.repo, relative):
            print(f"{relative}: skipped, the server has no such file or folder ({', '.join(m for m, _ in changes)})")
            continue
        if text is None:  # a new thing in a folder of things: the first mod's file is the base
            base, applied, fmt, kept = None, [], indent_format, False
        else:
            base = json.loads(text)
            formats = [f for f in (indent_format, lines_format) if f(json.loads(text)) == text]
            fmt, kept, applied = (formats[0] if formats else indent_format), bool(formats), []
        for mod, path in changes:
            with open(path, encoding="utf-8-sig") as file:
                change = json.load(file)
            base = change if base is None else merge(base, change)
            applied.append(mod)
        if base is None:
            continue
        target = os.path.join(args.out, *relative.split("/"))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        merged = fmt(base) or indent_format(base)
        assert json.loads(merged) == base
        with open(target, "w", encoding="utf-8", newline="\n") as file:
            file.write(merged)
        report[relative] = applied
        what = "new" if text is None else f"layout {'kept' if kept else 'reindented'}"
        print(f"{relative}: {len(applied)} mod(s) ({', '.join(applied)}); {what}")
    return report


if __name__ == "__main__":
    main()
