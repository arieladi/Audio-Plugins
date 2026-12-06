#!/usr/bin/env python3
"""Refuse text that must not be published.

The list of patterns is NOT in this repository. It is read from the file named by --list (on a developer's
machine: private/forbidden-words.txt, which git ignores) or from the environment variable WORD_GUARD_LIST
(in CI: a repository secret). One pattern per line: a regular expression, matched without regard to case;
after a TAB, an optional regular expression of file paths where that pattern is allowed. Lines that start
with # are comments.

It checks every tracked text file, or with --message-file one commit message, or with --range the messages
of a commit range. A hit prints the place and the pattern's number, never the pattern itself, so a public
log does not repeat the word. Exit 0: clean. Exit 1: hits. Exit 2: no list (pass --allow-missing to treat
that as clean, for a fork that has no secret).
"""
import argparse
import os
import re
import subprocess
import sys

SKIP_DIRS = re.compile(r"(^|/)(ThirdParty|third_party|upstream)/")


def load(path):
    text = None
    if path and os.path.isfile(path):
        text = open(path, encoding="utf-8").read()
    elif os.environ.get("WORD_GUARD_LIST"):
        text = os.environ["WORD_GUARD_LIST"]
    if text is None:
        return None
    rules = []
    for line in text.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        pattern, _, allowed = line.partition("\t")
        rules.append((re.compile(pattern.strip(), re.I), re.compile(allowed.strip()) if allowed.strip() else None))
    return rules


def git(*args):
    return subprocess.run(["git", *args], capture_output=True, text=True, encoding="utf-8", errors="replace").stdout


def scan_text(name, text, rules, hits):
    for number, line in enumerate(text.splitlines(), 1):
        for index, (pattern, allowed) in enumerate(rules, 1):
            if pattern.search(line) and not (allowed and allowed.search(name)):
                hits.append(f"{name}:{number}: pattern #{index}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", default="private/forbidden-words.txt")
    ap.add_argument("--message-file")
    ap.add_argument("--range")
    ap.add_argument("--allow-missing", action="store_true")
    a = ap.parse_args()
    rules = load(a.list)
    if rules is None:
        print("word guard: no list (private/forbidden-words.txt or WORD_GUARD_LIST)")
        return 0 if a.allow_missing else 2
    hits = []
    if a.message_file:
        scan_text("commit message", open(a.message_file, encoding="utf-8", errors="replace").read(), rules, hits)
    elif a.range:
        for sha in git("rev-list", a.range).split():
            scan_text(f"message of {sha[:9]}", git("log", "-1", "--format=%B", sha), rules, hits)
    else:
        for name in git("ls-files").splitlines():
            if SKIP_DIRS.search(name):
                continue
            try:
                data = open(name, "rb").read()
            except OSError:
                continue
            if b"\0" in data[:4096]:
                continue
            scan_text(name, data.decode("utf-8", errors="replace"), rules, hits)
            for index, (pattern, allowed) in enumerate(rules, 1):
                if pattern.search(name) and not (allowed and allowed.search(name)):
                    hits.append(f"{name}: file name, pattern #{index}")
    for h in hits:
        print(h)
    print(f"word guard: {len(hits)} hit(s), {len(rules)} pattern(s)")
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
