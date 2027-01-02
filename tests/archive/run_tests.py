"""Run with: python tests/archive/run_tests.py <extract_test.exe> [wine]."""
import gzip
import io
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import zipfile

exe = str(Path(sys.argv[1]).resolve())
wine = sys.argv[2:]  # optional Wine executable

def winpath(path):
    return "Z:" + str(path).replace("/", "\\") if wine else str(path)

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    long_name = "pack/" + "a" * 110 + "/file.txt"

    def run(archive, expected, content=None, name="pack/data.txt"):
        dest = root / (archive.stem + "-out")
        subprocess.run(wine + [exe, winpath(archive), winpath(dest), expected], check=True)
        if content is not None:
            assert (dest / name).read_bytes() == content

    zip_path = root / "good.zip"
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("pack/", b"")
        archive.writestr("pack/data.txt", b"zip content")
    run(zip_path, "ok", b"zip content")

    tar_path = root / "good.tar.gz"
    with tarfile.open(tar_path, "w:gz", format=tarfile.GNU_FORMAT) as archive:
        directory = tarfile.TarInfo("./")
        directory.type = tarfile.DIRTYPE
        archive.addfile(directory)
        data = b"gnu content"
        item = tarfile.TarInfo(long_name)
        item.size = len(data)
        archive.addfile(item, io.BytesIO(data))
    run(tar_path, "ok", b"gnu content", long_name)

    bad = root / "traversal.zip"
    with zipfile.ZipFile(bad, "w") as archive:
        archive.writestr("../escaped.txt", b"bad")
    run(bad, "fail")
    assert not (root / "escaped.txt").exists()

    bad = root / "alias.zip"
    with zipfile.ZipFile(bad, "w") as archive:
        archive.writestr("pack../data.txt", b"bad")
    run(bad, "fail")

    bad = root / "directory.tar.gz"
    item = tarfile.TarInfo("pack/")
    item.type = tarfile.DIRTYPE
    item.size = 1024
    with gzip.open(bad, "wb") as archive:
        archive.write(item.tobuf(format=tarfile.GNU_FORMAT) + bytes(2048))
    run(bad, "fail")

    bad = root / "corrupt.tar.gz"
    data = bytearray(tar_path.read_bytes())
    data[-8] ^= 1
    bad.write_bytes(data)
    run(bad, "fail")
    print("archive extraction tests passed")
