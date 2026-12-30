"""Add missing BN loading art to the local data tree. Existing art may be customized."""

import os
import shutil
import tarfile
import tempfile
from pathlib import Path, PurePosixPath
from urllib.request import urlopen


ARCHIVE = "https://github.com/cataclysmbn/loading-screen/releases/download/release/loading-screens.tar.gz"


def add_images(archive, root):
    data = (root / "data").resolve()
    added = 0
    for member in archive:
        path = PurePosixPath(member.name)
        if not member.isfile() or path.suffix.lower() not in {".png", ".webp"}:
            continue
        if not path.parts or path.parts[0] != "data" or ".." in path.parts:
            raise ValueError(f"Unexpected image path {member.name!r}")
        target = (root / path).resolve()
        if not target.is_relative_to(data):
            raise ValueError(f"Image outside local data tree {member.name!r}")
        if target.exists():
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as tmp:
            scratch = Path(tmp.name)
        try:
            with archive.extractfile(member) as src, scratch.open("wb") as dst:
                shutil.copyfileobj(src, dst)
            try:
                os.link(scratch, target)
            except FileExistsError:
                continue
            print(path)
            added += 1
        finally:
            scratch.unlink()
    return added


if __name__ == "__main__":
    with urlopen(ARCHIVE, timeout=60) as response, tarfile.open(fileobj=response, mode="r|gz") as archive:
        count = add_images(archive, Path(__file__).resolve().parents[2])
    print(f"Added {count} loading images.")
