#!/usr/bin/env python3
"""Static anti-pattern gate for wxFortress (Python 3 standard library only).

Run from anywhere inside the repository:

    python3 scripts/check_static_gates.py            # full scan
    python3 scripts/check_static_gates.py --diff     # hygiene check limited to lines added since origin/master
    python3 scripts/check_static_gates.py --diff REF # same, against REF

Checks:
  1. src/ (excl. src/Sounds/AudioFile/): banned APIs, including the C library PRNG (rand / srand).
  2. external/BioCore/ and tests/ut_BioCore*.cpp: 7-bit ASCII, line length (BioCore only), BioCore
     bans, include order, no else-if, no struct / class / union body in external/BioCore/src/*.cpp.
  3. CMake: no fast-math flags (floating-point determinism).
  4. LF line endings and no UTF-8 BOM on the tooling configs, resources/levels.txt,
     resources/config/alsoft.ini (also 7-bit ASCII), scripts/*.py,
     src/, external/BioCore/ and tests/ (text files tracked by Git, or untracked and not ignored). For tracked files the
     line endings are read from the index, so a Windows checkout with core.autocrlf gives the
     same result as Linux CI.
  5. Public hygiene: no hardcoded local user directories or RFC1918 LAN addresses in first-party
     configs, scripts and sources (tracked, or untracked and not ignored).

Exit status: 0 when there are no findings, 1 otherwise.
"""

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

BANNED = re.compile(
    r'\b(SetThreadPriority|SetPriorityClass|SetThreadAffinityMask|SetProcessAffinityMask|'
    r'TerminateThread|SuspendThread|wxYield|wxClientDC|AddPendingEvent|_POSIX_VER)\b|'
    r'\.detach\s*\(|\bcatch\s*\(\s*\.\.\.\s*\)'
)
# C library PRNG in the application sources: use <random> engines instead.
SRC_PRNG = re.compile(r'\b(rand|srand)\s*\(')
# BioCore technical bans: C library PRNG, threads, packed structs, catch-all, detached threads.
BIOCORE_BANNED = re.compile(
    r'\b(srand|rand|RAND_MAX)\b|\bstd::thread\b|#\s*pragma\s+pack\b|'
    r'\bcatch\s*\(\s*\.\.\.\s*\)|\.detach\s*\('
)
FAST_MATH = re.compile(r'(?<![\w-])-ffast-math\b|/fp:fast\b')
INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])')
ELSE_IF = re.compile(r'\belse\s+if\b')
# struct / class / union definitions (a body follows); forward declarations have no '{'.
CPP_RECORD = re.compile(r'\b(?:struct|class|union)\b\s*(?:\w+\s*)?(?:final\s*)?(?::[^;{}()]*)?\{')
SRC_EXT = {".cpp", ".cc", ".c", ".h", ".hpp"}
MAX_LINE = 140

# Public hygiene: per-user home directories (Windows, macOS, Linux) and private IPv4 ranges.
_OCTET = r'(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)'
LOCAL_PATH = re.compile(r'\b[A-Za-z]:[\\/]+Users[\\/]|(?<![\w.~-])/(?:Users|home)/[A-Za-z0-9._-]+/')
LAN_IP = re.compile(
    r'(?<![\w.])(?:10\.' + _OCTET + r'|192\.168|172\.(?:1[6-9]|2\d|3[01]))'
    r'\.' + _OCTET + r'\.' + _OCTET + r'(?![\w.])'
)

AUDIOFILE = ("src", "Sounds", "AudioFile")
BIOCORE_TESTS = ("tests/ut_BioCore.cpp", "tests/ut_BioCoreStage2.cpp", "tests/ut_BioCoreCurator.cpp")
FAST_MATH_FILES = ("CMakeLists.txt", "external/BioCore/CMakeLists.txt")
# Directories whose files must be LF-only and BOM-free (in addition to EOL_FILES and scripts/*.py).
EOL_DIRS = ("src", "external/BioCore", "tests")
EOL_FILES = (".clang-tidy", ".clang-format", "resources/levels.txt", "resources/config/alsoft.ini")
# Shipped config files that must also be 7-bit ASCII (parsed by third-party loaders).
ASCII_FILES = ("resources/config/alsoft.ini",)
# First-party configs, scripts and sources scanned by the public-hygiene check.
HYGIENE_PREFIXES = (
    ".clang-tidy", ".clang-format", ".gitignore", ".gitmodules", ".github/", "scripts/", "cmake/",
    "CMakeLists.txt", "build-all.bat", "external/.cmake/", "external/CMakeLists.txt",
    "external/BioCore/", "src/", "tests/",
)
UTF8_BOM = b"\xef\xbb\xbf"


def rel(path):
    """Repository-relative POSIX path string."""
    return path.relative_to(ROOT).as_posix()


def files(root):
    p = ROOT / root
    if p.is_file():
        return [p]
    if not p.is_dir():
        return []
    return [f for f in sorted(p.rglob("*")) if f.is_file()]


def is_audiofile(path):
    return path.relative_to(ROOT).parts[:3] == AUDIOFILE


def git(*args):
    """Run git in the repository root; returns stdout bytes or None when git is unavailable."""
    try:
        res = subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, check=False)
    except OSError:
        return None
    return res.stdout if res.returncode == 0 else None


def tracked_files():
    """Tracked paths (POSIX, repository-relative) mapped to their index line-ending info (i/...)."""
    out = git("ls-files", "--eol", "-z")
    if out is None:
        return None
    result = {}
    for entry in out.decode("utf-8", errors="replace").split("\0"):
        if not entry:
            continue
        info, _, path = entry.partition("\t")
        fields = info.split()
        result[path] = fields[0] if fields else ""
    return result


def strip_code(text):
    """Blank out comments and string / char literals, keeping newlines and line numbers."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and nxt == "*":
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append(re.sub(r"[^\n]", " ", text[i:end]))
            i = end
        elif c == '"' or (c == "'" and not (i > 0 and text[i - 1].isalnum())):
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(" " * (min(j + 1, n) - i))
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def check_src(hits):
    """1. Application sources: banned APIs and the C library PRNG."""
    for p in files("src"):
        if p.suffix not in SRC_EXT or is_audiofile(p):
            continue
        for idx, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            s = line.strip()
            if s.startswith("//") or s.startswith("*"):
                continue
            if BANNED.search(line):
                hits.append(f"{rel(p)}:{idx}: banned API: {s}")
            if SRC_PRNG.search(line):
                hits.append(f"{rel(p)}:{idx}: banned C PRNG (use <random>): {s}")


def check_biocore(hits):
    """2. BioCore and its test suite."""
    biocore = files("external/BioCore")
    for name in BIOCORE_TESTS:
        biocore += files(name)
    for p in biocore:
        data = p.read_bytes()
        bad = next((i for i, b in enumerate(data) if b > 127), None)
        if bad is not None:
            hits.append(f"{rel(p)}: non-ASCII byte at offset {bad}")
        text = data.decode("ascii", errors="replace")
        lines = text.splitlines()
        parts = p.relative_to(ROOT).parts
        in_biocore_dir = parts[:2] == ("external", "BioCore")
        if in_biocore_dir:
            for idx, line in enumerate(lines, 1):
                if len(line) > MAX_LINE:
                    hits.append(f"{rel(p)}:{idx}: line-length {len(line)} > {MAX_LINE}")
        if p.suffix not in SRC_EXT:
            continue
        for idx, line in enumerate(lines, 1):
            if BIOCORE_BANNED.search(line):
                hits.append(f"{rel(p)}:{idx}: banned in BioCore: {line.strip()}")
        seen_quote = False
        for idx, line in enumerate(lines, 1):
            m = INCLUDE.match(line)
            if not m:
                continue
            if m.group(1) == '"':
                seen_quote = True
            elif seen_quote:
                hits.append(f'{rel(p)}:{idx}: include-order: <...> after "...": {line.strip()}')
        code = strip_code(text)
        for m in ELSE_IF.finditer(code):
            hits.append(f"{rel(p)}:{code.count(chr(10), 0, m.start()) + 1}: no-else-if")
        if parts[:3] == ("external", "BioCore", "src") and len(parts) == 4 and p.suffix == ".cpp":
            for m in CPP_RECORD.finditer(code):
                line_no = code.count("\n", 0, m.start()) + 1
                hits.append(f"{rel(p)}:{line_no}: no-cpp-record: {lines[line_no - 1].strip()}")


def check_fast_math(hits):
    """3. Floating-point determinism: no fast-math in the build scripts."""
    for name in FAST_MATH_FILES:
        for p in files(name):
            for idx, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if FAST_MATH.search(line):
                    hits.append(f"{rel(p)}:{idx}: fast-math flag: {line.strip()}")


def untracked_files():
    """Untracked, not ignored paths (POSIX, repository-relative); empty when git is unavailable."""
    out = git("ls-files", "--others", "--exclude-standard", "-z") or b""
    return {n for n in out.decode("utf-8", errors="replace").split("\0") if n}


def is_eol_target(name):
    if name in EOL_FILES:
        return True
    if name.startswith("scripts/") and name.count("/") == 1 and name.endswith(".py"):
        return True
    return name.startswith(tuple(root + "/" for root in EOL_DIRS)) and not name.startswith("/".join(AUDIOFILE) + "/")


def eol_targets(tracked):
    """Text files under the LF / no-BOM rule: tracked or untracked-not-ignored when git is available,
    so stray local build outputs never take part; binary files (index -text / NUL bytes) are skipped."""
    if tracked is not None:
        names = set(tracked) | untracked_files()
    else:
        names = {rel(p) for p in [ROOT / n for n in EOL_FILES] + list((ROOT / "scripts").glob("*.py")) if p.is_file()}
        names |= {rel(p) for root in EOL_DIRS for p in files(root)}
    for name in sorted(names):
        p = ROOT / name
        if not is_eol_target(name) or not p.is_file():
            continue
        index_eol = tracked.get(name) if tracked is not None else None
        if index_eol == "i/-text":
            continue
        data = p.read_bytes()
        if not index_eol and b"\0" in data:
            continue
        yield name, index_eol, data


def check_ascii(hits):
    """4b. 7-bit ASCII on the shipped config files."""
    for name in ASCII_FILES:
        for p in files(name):
            data = p.read_bytes()
            bad = next((i for i, b in enumerate(data) if b > 127), None)
            if bad is not None:
                hits.append(f"{rel(p)}: non-ASCII byte at offset {bad}")


def check_eol(hits, tracked):
    """4. LF-only line endings (index content for tracked files) and no UTF-8 BOM."""
    for name, index_eol, data in eol_targets(tracked):
        if data.startswith(UTF8_BOM):
            hits.append(f"{name}: UTF-8 BOM")
        if index_eol:
            if index_eol in ("i/crlf", "i/mixed"):
                hits.append(f"{name}: CRLF line endings in the Git index ({index_eol})")
        elif b"\r" in data:
            hits.append(f"{name}: CR line endings")


def hygiene_line(hits, where, line):
    s = line.strip()
    if LOCAL_PATH.search(line):
        hits.append(f"{where}: hardcoded local user path: {s}")
    if LAN_IP.search(line):
        hits.append(f"{where}: private LAN address: {s}")


def check_hygiene(hits, tracked):
    """5. Public hygiene over first-party configs, scripts and sources (tracked or not ignored)."""
    if tracked is not None:
        names = sorted(set(tracked) | untracked_files())
    else:
        names = sorted({rel(p) for prefix in HYGIENE_PREFIXES for p in files(prefix.rstrip("/"))})
    for name in names:
        if not name.startswith(HYGIENE_PREFIXES):
            continue
        p = ROOT / name
        if not p.is_file() or is_audiofile(p):
            continue
        data = p.read_bytes()
        if b"\0" in data:
            continue
        for idx, line in enumerate(data.decode("utf-8", errors="replace").splitlines(), 1):
            hygiene_line(hits, f"{name}:{idx}", line)


def check_hygiene_diff(hits, ref):
    """5 (--diff). Public hygiene over every line added since REF (any tracked file)."""
    # Explicit prefixes and unquoted paths: diff.noprefix / diff.mnemonicPrefix / core.quotePath
    # must not turn every file into an unparsed (silently skipped) header.
    out = git(
        "-c", "core.quotePath=false", "diff", "--unified=0", "--no-color", "--no-ext-diff", "--no-textconv",
        "--src-prefix=a/", "--dst-prefix=b/", ref, "--",
    )
    if out is None:
        hits.append(f"--diff: cannot diff against '{ref}' (unknown revision or git unavailable)")
        return
    name, line_no = None, 0
    hunk = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")
    for line in out.decode("utf-8", errors="replace").splitlines():
        if line.startswith("+++ "):
            header = line[4:]
            if header.startswith('"') and header.endswith('"'):
                header = header[1:-1]
            name = header[2:] if header.startswith("b/") else None
            continue
        m = hunk.match(line)
        if m:
            line_no = int(m.group(1))
            continue
        if name and line.startswith("+"):
            hygiene_line(hits, f"{name}:{line_no}", line[1:])
            line_no += 1


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--diff", nargs="?", const="origin/master", metavar="REF",
        help="limit the public-hygiene check to lines added since REF (default: origin/master)",
    )
    args = parser.parse_args()

    os.chdir(ROOT)
    tracked = tracked_files()
    hits = []
    check_src(hits)
    check_biocore(hits)
    check_fast_math(hits)
    check_eol(hits, tracked)
    check_ascii(hits)
    if args.diff is not None:
        check_hygiene_diff(hits, args.diff)
    else:
        check_hygiene(hits, tracked)

    if hits:
        print("ANTI-PATTERN GATE FAILED:")
        print("\n".join(hits))
        return 1
    print("ANTI-PATTERN GATE PASSED (0 findings)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
