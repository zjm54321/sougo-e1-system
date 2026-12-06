"""Shared host-side build primitives; subprocesses always use argument vectors."""

from __future__ import annotations

import contextlib
import fcntl
import os
import shutil
import subprocess
import sys
from collections.abc import Iterator
from pathlib import Path
from typing import TextIO

REPO_ROOT = Path(__file__).resolve().parents[2]


def paths() -> tuple[Path, Path]:
    """Resolve the established firmware workspace and output environment."""
    work = Path(os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") or REPO_ROOT / ".work").absolute()
    out = Path(os.environ.get("SOGOU_OUT_DIR") or (
        work / "out" if os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") else REPO_ROOT / "out"
    )).absolute()
    os.environ.update(SOGOU_WORK_DIR=str(work), SOGOU_OUT_DIR=str(out))
    return work, out


def run(*args: str | Path, cwd: Path | None = None, output: Path | None = None,
        input_file: Path | None = None, check: bool = True) -> int:
    """Run a host tool, streaming combined output into the active build log."""
    with contextlib.ExitStack() as stack:
        source = stack.enter_context(input_file.open("rb")) if input_file else None
        destination = stack.enter_context(output.open("w")) if output else None
        with subprocess.Popen([str(arg) for arg in args], cwd=cwd, stdin=source,
                              stdout=destination or subprocess.PIPE,
                              stderr=None if destination else subprocess.STDOUT, text=True) as process:
            if process.stdout:
                for line in process.stdout:
                    print(line, end="", flush=True)
            status = process.wait()
    if check and status:
        raise subprocess.CalledProcessError(status, [str(arg) for arg in args])
    return status


def capture(*args: str | Path, cwd: Path | None = None) -> str:
    """Capture a successful host command without invoking a shell."""
    return subprocess.check_output([str(arg) for arg in args], cwd=cwd, text=True).strip()


def require(condition: bool, message: str) -> None:
    """Fail a build contract independently of Python optimization settings."""
    if not condition:
        raise ValueError(message)


def nonempty(path: Path) -> None:
    """Require an existing nonempty artifact."""
    require(path.is_file() and path.stat().st_size > 0, f"Missing input: {path}")


def install(source: Path, destination: Path, mode: int = 0o644) -> None:
    """Install a file without inheriting source ownership."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink():
        destination.unlink()
    shutil.copyfile(source, destination)
    destination.chmod(mode)


def copy_tree(source: Path, destination: Path) -> None:
    """Copy an overlay, replacing destination links rather than following them."""
    destination.mkdir(parents=True, exist_ok=True)
    for item in source.iterdir():
        target = destination / item.name
        if item.is_symlink():
            if target.is_symlink() or target.is_file():
                target.unlink()
            target.symlink_to(item.readlink())
        elif item.is_dir():
            if target.is_symlink():
                target.unlink()
            copy_tree(item, target)
            target.chmod(item.stat().st_mode & 0o7777)
        else:
            install(item, target, item.stat().st_mode & 0o7777)


def symlink(target: str, destination: Path) -> None:
    """Replace a file or symlink with the requested target."""
    destination.unlink(missing_ok=True)
    destination.symlink_to(target)


def remove_tree(path: Path, parent: Path) -> None:
    """Inspect and remove only a fixed, unmounted, non-symlink staging tree."""
    require(not path.is_symlink() and path.resolve().parent == parent.resolve(),
            f"Refusing symlinked staging path: {path}")
    if path.exists():
        mounts = capture("findmnt", "-rn", "-o", "TARGET").splitlines()
        require(not any(mount == str(path) or mount.startswith(str(path) + "/") for mount in mounts),
                f"Staging tree is mounted: {path}")
        print(f"Replacing staging tree: {path}")
        for entry in path.iterdir():
            print(f"Removing stage: {entry}")
        shutil.rmtree(path)


@contextlib.contextmanager
def lock(path: Path, message: str) -> Iterator[None]:
    """Hold a nonblocking advisory lock throughout a firmware stage."""
    with path.open("a") as handle:
        try:
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise RuntimeError(message) from error
        yield


class Tee:
    """Write Python and streamed child output to the console and a stage log."""

    def __init__(self, console: TextIO, log: TextIO) -> None:
        self.console = console
        self.log = log

    def write(self, text: str) -> int:
        self.console.write(text)
        self.log.write(text)
        return len(text)

    def flush(self) -> None:
        self.console.flush()
        self.log.flush()


@contextlib.contextmanager
def logging(path: Path, append: bool = False) -> Iterator[None]:
    """Duplicate stage output without process substitutions or shell pipelines."""
    with path.open("a" if append else "w") as handle:
        with contextlib.redirect_stdout(Tee(sys.stdout, handle)), contextlib.redirect_stderr(Tee(sys.stderr, handle)):
            yield


def stamp(path: Path | None) -> None:
    """Publish a Meson completion marker only after successful verification."""
    if path:
        path.write_text("verified\n")


def merge_config(config: Path, *fragments: Path) -> None:
    """Merge Kconfig requests in Python before Kbuild resolves dependencies."""
    lines = config.read_text().splitlines()
    for fragment in fragments:
        for line in fragment.read_text().splitlines():
            if line.startswith("CONFIG_") and "=" in line:
                name = line.split("=", 1)[0]
            elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
                name = line.split()[1]
            else:
                continue
            lines = [old for old in lines if not old.startswith(name + "=")
                     and old != f"# {name} is not set"]
            lines.append(f"# {name} is not set" if line == name + "=n" else line)
    config.write_text("\n".join(lines) + "\n")


def verify_config(config: Path, fragment: Path) -> None:
    """Reject dependency-induced drops from the maintained kernel fragment."""
    actual = set(config.read_text().splitlines())
    for setting in fragment.read_text().splitlines():
        if setting == "# CONFIG_FRAMEBUFFER_CONSOLE is not set":
            expected = setting
        elif setting.startswith("CONFIG_") and "=" in setting:
            expected = f"# {setting.split('=', 1)[0]} is not set" if setting.endswith("=n") else setting
        else:
            continue
        require(expected in actual, f"Unmet kernel configuration request: {setting}")


def raw_clang() -> Path:
    """Use Clang's freestanding compiler behind a Nix native libc wrapper."""
    compiler = Path(shutil.which("clang") or "clang").absolute()
    original = compiler.parent.parent / "nix-support/orig-cc"
    return Path(original.read_text().strip()) / "bin/clang" if original.is_file() else compiler
