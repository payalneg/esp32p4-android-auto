#!/usr/bin/env python3
"""Find build trees and git records that were made under a different path.

This repository is reachable through a junction (`C:\\Users\\<user>\\work` ->
`D:\\work`) and is checked out in several git worktrees. CMake writes the
absolute source path into `build_*/CMakeCache.txt`, Flutter into
`.dart_tool/flutter_build/*/*.d`, and git into `.git/worktrees/*/gitdir`.
Configure through one name and build through the other and the caches go
stale in ways that do not look like stale caches:

  * ninja decides nothing changed and silently rebuilds nothing;
  * reconfigure appends a second `@"…/toolchain/cflags"` to the flags, and gcc
    dies with "too many @-files" while ccache appears to hang;
  * Flutter assembles an empty asset bundle, so the APK ships without the
    firmware images it is supposed to carry.

Usage:
    python scripts/check_build_paths.py            # report only
    python scripts/check_build_paths.py --fix      # delete stale trees + repair git

Exit code is 0 when everything points at the canonical path, 1 otherwise.
"""

import argparse
import os
import shutil
import subprocess
import sys


def norm(path):
    return os.path.normcase(os.path.normpath(path.replace("/", os.sep)))


def real(path):
    return os.path.normcase(os.path.normpath(os.path.realpath(path)))


def run_git(root, *args):
    try:
        out = subprocess.run(["git", "-C", root, *args],
                             capture_output=True, text=True, check=True)
        return out.stdout
    except (OSError, subprocess.CalledProcessError):
        return ""


def cmake_home(cache):
    try:
        with open(cache, encoding="utf-8-sig", errors="replace") as f:
            for line in f:
                if line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL="):
                    return line.split("=", 1)[1].strip()
    except OSError:
        pass
    return None


def dart_dep_roots(path):
    """Absolute repo roots referenced by a Flutter build depfile."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        return set()
    roots = set()
    for token in text.split():
        token = token.strip('"')
        if len(token) > 3 and token[1] == ":" and token[2] in "\\/":
            roots.add(token)
    return roots


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", default=None,
                    help="repository root (default: the git worktree of this script)")
    ap.add_argument("--fix", action="store_true",
                    help="delete stale build trees and repair git worktree records")
    args = ap.parse_args(argv[1:])

    root = os.path.abspath(args.root or os.path.join(os.path.dirname(__file__), ".."))
    canonical = real(root)
    typed = norm(root)
    problems = []

    print(f"repo        : {root}")
    print(f"canonical   : {os.path.realpath(root)}")
    if canonical != typed:
        problems.append(
            f"the repository was opened through a link/junction: {root} -> "
            f"{os.path.realpath(root)}. Use the real path (D:\\work\\...) as the "
            f"canonical one; the junction stays for compatibility only.")

    # ---- git worktree records -------------------------------------------------
    for block in run_git(root, "worktree", "list", "--porcelain").split("\n\n"):
        path = branch = None
        for line in block.splitlines():
            if line.startswith("worktree "):
                path = line[9:].strip()
            elif line.startswith("branch "):
                branch = line[7:].strip()
        if not path:
            continue
        if norm(path) != real(path):
            problems.append(
                f"git worktree {branch or '(detached)'} is registered as {path}, "
                f"which goes through a link; repair it to {os.path.realpath(path)}")

    # ---- build trees ----------------------------------------------------------
    stale_builds = []
    for name in sorted(os.listdir(root)):
        bdir = os.path.join(root, name)
        cache = os.path.join(bdir, "CMakeCache.txt")
        if not (name.startswith("build") and os.path.isdir(bdir) and os.path.isfile(cache)):
            continue
        home = cmake_home(cache)
        if home is None:
            continue
        if norm(home) != canonical:
            stale_builds.append(bdir)
            problems.append(
                f"{name}: configured for {home}, but the tree is at {root} "
                f"(rebuild from scratch: it is not incrementally safe)")

    # ---- flutter build cache --------------------------------------------------
    dart_build = os.path.join(root, ".dart_tool", "flutter_build")
    stale_dart = False
    if os.path.isdir(dart_build):
        for dirpath, _dirs, files in os.walk(dart_build):
            for fn in files:
                if not fn.endswith(".d"):
                    continue
                refs = dart_dep_roots(os.path.join(dirpath, fn))
                if refs and not any(norm(r).startswith(canonical) for r in refs):
                    stale_dart = True
                    break
            if stale_dart:
                break
    if stale_dart:
        problems.append(
            ".dart_tool/flutter_build references a different checkout - the asset "
            "bundle can come out empty (APK without firmware). Run: flutter clean")
    app_build = os.path.join(root, "flutter-application", "build")
    if stale_dart and os.path.isdir(app_build):
        problems.append("flutter-application/build is stale as well")

    # ---- report ---------------------------------------------------------------
    print()
    if not problems:
        print("ok: every cache, worktree record and build tree points at this path")
        return 0

    print(f"{len(problems)} problem(s):")
    for p in problems:
        print(f"  - {p}")

    if not args.fix:
        print("\nre-run with --fix to drop the stale build trees, the Flutter cache\n"
              "and repair git's worktree records")
        return 1

    # ---- fix ------------------------------------------------------------------
    print("\nfixing:")
    for bdir in stale_builds:
        shutil.rmtree(bdir, ignore_errors=True)
        print(f"  removed {bdir}")
    if stale_dart:
        shutil.rmtree(os.path.join(root, ".dart_tool"), ignore_errors=True)
        print(f"  removed {os.path.join(root, '.dart_tool')}")
        if os.path.isdir(app_build):
            shutil.rmtree(app_build, ignore_errors=True)
            print(f"  removed {app_build}")

    for block in run_git(root, "worktree", "list", "--porcelain").split("\n\n"):
        path = None
        for line in block.splitlines():
            if line.startswith("worktree "):
                path = line[9:].strip()
        if path and os.path.isdir(path) and norm(path) != real(path):
            real_path = os.path.realpath(path)
            if os.path.isdir(real_path):
                run_git(real_path, "worktree", "repair")
                print(f"  git worktree repair: {real_path}")

    print("\ndone - reconfigure/rebuild what was removed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
