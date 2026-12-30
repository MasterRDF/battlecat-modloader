#!/usr/bin/env python3
"""Publish the mod tree for the mod loader's file-by-file updates.

The mod lives as plain files in one tree (default <mods>/tree): one folder per mod, as in the game's
mods folder. Players get every file of it except each mod's server/ folder (server data, merged into the server by
merge_mods.py) and its files are served by content:

  <mods>/objects/<sha256>          one file per distinct content, named by its SHA-256
  <mods>/index.txt                 what the loader reads: the release number and every file's hash, size and path
  <mods>/releases/index_r<N>.txt   every published index, for the record and to roll back
  <mods>/seed_r<N>.tar.gz          the whole client tree of release N, for a first install (one download, not 17,000)

The loader compares index.txt with what is on the PC and downloads only the files whose hash differs. A file is
written to objects/ before the index that names it is published, and index.txt is replaced in one rename, so a player
who syncs while this runs sees either the old release or the new one, never half of one.

  publish_mods.py                 publish the tree as a new release if it changed (prints what changed)
  publish_mods.py --dry-run       only print what would change
  publish_mods.py --seed          also build a new seed archive (after big changes, so fresh installs stay quick)
  publish_mods.py --rollback N    publish release N's index again as a new release (its objects must still exist)

Objects and seeds no longer named by the last KEEP releases are deleted afterwards.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

PACK = "mods"                       # the name the loader keeps this server's mods under (mods\.modloader\<pack>.*): --pack
REPLACES = []                       # old packs this one takes the place of on players' PCs: --replaces
KEEP = 5                            # releases whose objects are kept
SEED_SHARE = 50                     # the loader takes the seed when it would download more than this % of its size


def sha256(path):
    d = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            d.update(block)
    return d.hexdigest()


def client_files(tree):
    """(path relative to the mods folder, absolute path) for every file players get."""
    out = []
    for top in sorted(os.listdir(tree)):
        top_path = os.path.join(tree, top)
        if top.startswith(".") or not os.path.isdir(top_path):
            continue
        for dirpath, dirnames, filenames in os.walk(top_path):
            rel_dir = os.path.relpath(dirpath, tree).replace(os.sep, "/")
            if rel_dir == top:
                dirnames[:] = [d for d in dirnames if d != "server"]   # server data stays on the server
            dirnames.sort()
            for name in sorted(filenames):
                rel = f"{rel_dir}/{name}"
                if "\n" in rel or "\r" in rel or "\\" in rel or "/../" in f"/{rel}/" or rel.endswith(".mlpart"):
                    sys.exit(f"refusing a file name the loader would not accept: {rel!r}")
                out.append((rel, os.path.join(dirpath, name)))
    # Windows does not tell names apart by case: two such paths would be one file on players' PCs.
    seen = {}
    for rel, _ in out:
        other = seen.setdefault(rel.lower(), rel)
        if other != rel:
            sys.exit(f"two files differ only in case, which Windows cannot hold apart: {other!r} and {rel!r}")
    return out


def load_cache(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def hash_tree(tree, cache_path):
    """[(sha, size, rel, abs)], rehashing only files whose size, mtime or inode changed since the last run."""
    cache = load_cache(cache_path)
    fresh, entries, hashed = {}, [], 0
    for rel, full in client_files(tree):
        st = os.stat(full)
        key = f"{st.st_size}:{st.st_mtime_ns}:{st.st_ino}"
        known = cache.get(rel)
        if known and known[0] == key:
            digest = known[1]
        else:
            digest = sha256(full)
            hashed += 1
        fresh[rel] = [key, digest]
        entries.append((digest, st.st_size, rel, full))
    tmp = cache_path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(fresh, f)
    os.replace(tmp, cache_path)
    print(f"{len(entries)} files in the tree ({hashed} hashed anew)")
    return entries


def read_index(path):
    """(release, seed line or None, {rel: (sha, size)}) of an index file, or (0, None, {}) if there is none."""
    release, seed, files = 0, None, {}
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                line = line.rstrip("\n")
                if line.startswith("pack "):
                    release = int(line.split()[2])
                elif line.startswith("seed "):
                    seed = line
                elif line.startswith("f "):
                    _, digest, size, rel = line.split(" ", 3)
                    files[rel] = (digest, int(size))
    except OSError:
        pass
    return release, seed, files


def write_index(path, release, seed_line, files):
    lines = [
        "# Mod index, read by the mod loader (version.dll). Written by publish_mods.py; do not edit by hand.",
        "index 1",
        f"pack {PACK} {release}",
    ]
    if seed_line:
        lines.append(seed_line)
    lines += [f"replaces {name}" for name in REPLACES]
    lines += [f"f {digest} {size} {rel}" for rel, (digest, size) in sorted(files.items())]
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(tmp, path)


def put_objects(mods, entries):
    objects = os.path.join(mods, "objects")
    os.makedirs(objects, exist_ok=True)
    added = 0
    for digest, size, rel, full in entries:
        target = os.path.join(objects, digest)
        if os.path.exists(target) and os.path.getsize(target) == size:
            continue
        tmp = target + ".tmp"
        shutil.copyfile(full, tmp)
        if sha256(tmp) != digest:
            os.remove(tmp)
            sys.exit(f"{rel} changed while it was being published; run again")
        os.replace(tmp, target)
        added += 1
    return added


def build_seed(mods, tree, release, files):
    name = f"seed_r{release}.tar.gz"
    listing = os.path.join(mods, f".seed_r{release}.list")
    with open(listing, "w", encoding="utf-8", newline="\n") as f:
        for rel in sorted(files):
            f.write(rel + "\n")
    tmp = os.path.join(mods, name + ".tmp")
    print(f"building {name} (a few minutes)...")
    start = time.time()
    if shutil.which("nice") and sys.platform.startswith("linux"):  # GNU tar at low priority: the server keeps running
        subprocess.run(["nice", "-n", "15", "tar", "-czf", tmp, "-C", tree, "--no-recursion", "--verbatim-files-from",
                        "-T", listing], check=True)
    else:  # elsewhere (a Windows host): Python's own tar writer, the same archive
        import tarfile
        with tarfile.open(tmp, "w:gz", format=tarfile.GNU_FORMAT) as archive:
            for rel in sorted(files):
                archive.add(os.path.join(tree, *rel.split("/")), arcname=rel, recursive=False)
    os.remove(listing)
    os.replace(tmp, os.path.join(mods, name))
    size = os.path.getsize(os.path.join(mods, name))
    print(f"{name}: {size / 1048576:.0f} MB in {time.time() - start:.0f} s")
    return f"seed {name} {size} {release} {SEED_SHARE}"


def collect_garbage(mods):
    releases_dir = os.path.join(mods, "releases")
    names = sorted((int(n[len("index_r"):-len(".txt")]), n) for n in os.listdir(releases_dir)
                   if n.startswith("index_r") and n.endswith(".txt"))
    kept = names[-KEEP:]
    wanted, seeds = set(), set()
    for _, n in kept:
        _, seed, files = read_index(os.path.join(releases_dir, n))
        wanted.update(digest for digest, _ in files.values())
        if seed:
            seeds.add(seed.split()[1])
    objects = os.path.join(mods, "objects")
    dropped = 0
    for n in os.listdir(objects):
        if n not in wanted:
            os.remove(os.path.join(objects, n))
            dropped += 1
    for n in os.listdir(mods):
        if n.startswith("seed_r") and n.endswith(".tar.gz") and n not in seeds:
            os.remove(os.path.join(mods, n))
            print(f"deleted old seed {n}")
    if dropped:
        print(f"deleted {dropped} objects no release among the last {KEEP} names")


def main():
    global PACK, REPLACES
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--mods", required=True, help="the folder the server serves at /modloader/ (server.ini [Mods] PublishFolder)")
    parser.add_argument("--pack", default=PACK, help="the name players' loaders keep these mods under (keep it once chosen)")
    parser.add_argument("--replaces", default="", help="comma-separated names of older packs this one takes the place of")
    parser.add_argument("--tree", default=None, help="the mod tree (default: <mods>/tree)")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--seed", action="store_true", help="build a new seed archive for first installs")
    parser.add_argument("--rollback", type=int, metavar="N", help="publish release N again")
    args = parser.parse_args()
    PACK = args.pack
    REPLACES = [name for name in args.replaces.split(",") if name]
    mods = args.mods
    tree = args.tree or os.path.join(mods, "tree")
    index_path = os.path.join(mods, "index.txt")
    releases_dir = os.path.join(mods, "releases")
    os.makedirs(releases_dir, exist_ok=True)

    current, seed_line, old_files = read_index(index_path)

    if args.rollback is not None:
        _, rb_seed, files = read_index(os.path.join(releases_dir, f"index_r{args.rollback}.txt"))
        if not files:
            sys.exit(f"there is no release {args.rollback}")
        missing = [rel for rel, (digest, _) in files.items() if not os.path.exists(os.path.join(mods, "objects", digest))]
        if missing:
            sys.exit(f"release {args.rollback} cannot come back: {len(missing)} of its objects are gone")
        entries = None
    else:
        entries = hash_tree(tree, os.path.join(mods, ".publish_cache.json"))
        files = {rel: (digest, size) for digest, size, rel, _ in entries}

    added = [r for r in files if r not in old_files]
    removed = [r for r in old_files if r not in files]
    changed = [r for r in files if r in old_files and old_files[r] != files[r]]
    for label, rels in (("added", added), ("changed", changed), ("removed", removed)):
        for rel in rels[:40]:
            print(f"  {label:8} {rel}")
        if len(rels) > 40:
            print(f"  ... and {len(rels) - 40} more {label}")
    download = sum(files[r][1] for r in added + changed)
    print(f"release {current} -> {current + 1}: {len(added)} added, {len(changed)} changed, {len(removed)} removed; "
          f"players download {download / 1048576:.1f} MB")
    if not (added or changed or removed) and not args.seed:
        print("nothing changed; nothing published")
        return
    if args.dry_run:
        print("dry run: nothing published")
        return

    release = current + 1
    if entries is not None:
        print(f"{put_objects(mods, entries)} new objects stored")
    if args.seed or not seed_line:
        seed_line = build_seed(mods, tree, release, files)
    write_index(os.path.join(releases_dir, f"index_r{release}.txt"), release, seed_line, files)
    write_index(index_path, release, seed_line, files)
    print(f"published release {release}: {index_path}")
    collect_garbage(mods)


if __name__ == "__main__":
    main()
