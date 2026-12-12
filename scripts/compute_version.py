"""Replay the x360-native compute-version rules on the complete Git history."""
import os
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SUBJECT = re.compile(r"([a-z]+)(?:\([^)]*\))?(!)?: \S")
NUMBER = r"(0|[1-9][0-9]*)"
OVERRIDE = re.compile(rf"^Release-As: {NUMBER}\.{NUMBER}\.{NUMBER}\s*$", re.M)
CHANNELS = {"alpha": "Alpha Release", "beta": "Beta Release", "rc": "Release Candidate",
            "preview": "Technical Preview", "technical-preview": "Technical Preview"}


def replay(log):
    major = minor = patch = 0
    for record in log.split("\x1e"):
        subject, _, body = record.strip("\r\n").partition("\x1f")
        if not (match := SUBJECT.match(subject)):
            continue
        kind, bang = match.groups()
        breaking = bang or re.search(r"^BREAKING[ -]CHANGE: ", body, re.M)
        if target := OVERRIDE.search(body):
            version = tuple(map(int, target.groups()))
            if version <= (major, minor, patch):
                raise ValueError("Release-As must advance the version")
            major, minor, patch = version
        elif breaking and major:
            major, minor, patch = major + 1, 0, 0
        elif breaking or kind == "feat":
            minor, patch = minor + 1, 0
        elif kind in ("fix", "perf"):
            patch += 1
    return f"{major}.{minor}.{patch}"


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT).decode("utf-8", "replace").strip("\r\n")


def compute():
    if git("rev-parse", "--is-shallow-repository") != "false":
        raise ValueError("Version calculation requires full Git history")
    return replay(git("log", "--reverse", "--topo-order", "--format=%s%x1f%b%x1e", "HEAD"))


def build_version(base, event, ref, run):
    if event == "push" and ref.startswith("refs/tags/"):
        tag = ref.removeprefix("refs/tags/")
        suffix = "|".join(CHANNELS)
        if not re.fullmatch(rf"v{re.escape(base)}(?:-(?:{suffix})(?:\.{NUMBER})?)?", tag):
            raise ValueError(f"Tag {tag} does not match computed version {base} and channel")
        return tag[1:]
    if event in ("push", "pull_request", "workflow_dispatch"):
        if not re.fullmatch("[1-9][0-9]*", run):
            raise ValueError("Missing or invalid CI run number")
        return f"{base}-ci.{run}"
    return f"{base}-dev"


def current():
    return build_version(compute(), os.getenv("GITHUB_EVENT_NAME"), os.getenv("GITHUB_REF", ""),
                         os.getenv("GITHUB_RUN_NUMBER", ""))


if __name__ == "__main__":
    print(current())
