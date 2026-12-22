"""Tag-only release gate. No action is authorized by creating a package."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

from compute_version import CHANNELS, ROOT, git
from package import PACKAGES, PLATFORMS, REPOSITORY, archive_name, identity, require, validate_lock, verify


def authorize(source, actor, triggering_actor, qualified):
    require(source["repository"] == REPOSITORY and actor == triggering_actor == REPOSITORY.split("/")[0],
            "Only a maintainer tag push can publish")
    require(source["event"] == "push" and source["ref"] == "refs/tags/v" + source["version"],
            "Expected an exact version tag push")
    names = qualified.split()
    require(names and len(names) == len(set(names)) and set(names) <= set(PLATFORMS),
            "No valid distribution-qualified platform")
    return tuple(p for p in PLATFORMS if p in names)


def notes(version, directory=ROOT / "docs/releases"):
    suffix = version.partition("-")[2]
    channel = CHANNELS[suffix.split(".")[0]] if suffix else "Stable Release"
    title = f"n64-native v{version} — {channel}"
    path = directory / f"{version}.md"
    for file in (path, directory / f"{version}.pt-BR.md"):
        heading, _, body = file.read_text("utf-8").partition("\n")
        require(heading == "# " + title and body.strip(), f"Invalid notes in {file}")
    return path, title


def gh(*args):
    return subprocess.check_output(["gh", *args], timeout=180, text=True, encoding="utf-8").strip()


def check_remote(tag, sha):
    remote = gh("api", f"repos/{REPOSITORY}/commits/refs/tags/{tag}", "--jq", ".sha")
    require(remote == sha, "Remote tag moved")
    status = gh("api", f"repos/{REPOSITORY}/compare/{sha}...main", "--jq", ".status")
    require(status in ("ahead", "identical"), "Tag is outside main history")


def precedence(version):
    base, _, suffix = version.partition("-")
    identifiers = tuple((0, int(s)) if s.isdecimal() else (1, s) for s in suffix.split("."))
    return tuple(map(int, base.split("."))), not suffix, identifiers


def check_versions(version):
    previous = gh("api", "--paginate", f"repos/{REPOSITORY}/releases?per_page=100",
                  "--jq", ".[] | select(.draft == false) | .tag_name")
    for tag in previous.splitlines():
        require(precedence(version) > precedence(tag.removeprefix("v")), f"Cannot supersede {tag}")


def check_assets(paths, downloaded):
    require({p.name for p in downloaded.iterdir()} == {p.name for p in paths}, "Draft assets differ")
    for asset in paths:
        require((downloaded / asset.name).read_bytes() == asset.read_bytes(), f"Upload differs for {asset.name}")


def publish():
    source = identity()
    qualified = authorize(source, os.environ["GITHUB_ACTOR"], os.environ["GITHUB_TRIGGERING_ACTOR"],
                          os.environ.get("QUALIFIED_PLATFORMS", ""))
    validate_lock()
    version, sha = source["version"], source["commit"]
    tag = "v" + version
    require(git("rev-parse", "--verify", source["ref"] + "^{commit}") == sha, "Local tag differs")
    subprocess.run(["git", "merge-base", "--is-ancestor", sha, "refs/remotes/origin/main"], check=True)
    path, title = notes(version)
    # Every target must build, test and verify. Only qualified ones become public.
    built = {p: PACKAGES / archive_name(version, p) for p in PLATFORMS}
    assets = [built[p] for p in qualified]
    expected = {file.name + ext for file in built.values() for ext in ("", ".sha256")}
    require({p.name for p in PACKAGES.iterdir()} == expected, "Expected six archives and six checksums")
    for platform, file in built.items():
        verify(file, platform, source)
    check_remote(tag, sha)
    check_versions(version)
    release = ["--repo", REPOSITORY]
    prerelease = "-" in version
    gh("release", "create", tag, *map(str, assets), *release, "--verify-tag", "--target", sha,
       "--draft", "--title", title, "--notes-file", str(path), *(["--prerelease"] if prerelease else []))
    draft = json.loads(gh("release", "view", tag, *release, "--json", "isDraft,assets,tagName"))
    require(draft["isDraft"] and draft["tagName"] == tag and
            sorted(a["name"] for a in draft["assets"]) == sorted(p.name for p in assets), "Wrong draft")
    with tempfile.TemporaryDirectory() as temp:
        gh("release", "download", tag, *release, "--dir", temp)
        check_assets(assets, Path(temp))
    check_remote(tag, sha)
    check_versions(version)
    gh("release", "edit", tag, *release, "--draft=false", "--prerelease=" + str(prerelease).lower(),
       "--latest=" + str(not prerelease).lower())


if __name__ == "__main__":
    publish()
