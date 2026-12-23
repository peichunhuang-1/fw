#!/usr/bin/env python3
"""An example project's .deb from its GitHub Release, for lab.sh up --deb <project>[@<version>].

  release_deb.py <project>[@<version>] <arch> <cache folder>    prints the .deb's path (in the cache folder)

<project> is one of fw's example projects (a submodule under fw/examples/); its repository is the submodule's URL
next to fw's origin (github.com/<owner>/<project>). <version> is a release, 0.1.0 or v0.1.0 or 0.1.0-rc.2; without
it, the release of the commit fw's submodule records (the set released together). <arch> is the lab image's,
amd64 or arm64. The file is checked against the release's SHA256SUMS, and kept: a second call downloads nothing.

The repositories are public: no token is needed. One is used when there is one (GH_TOKEN, GITHUB_TOKEN or
`gh auth token`), for GitHub's higher rate limit. GITHUB_API_URL points elsewhere (the tests' fake GitHub).
"""

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
API = os.environ.get("GITHUB_API_URL", "https://api.github.com").rstrip("/")


def fail(msg):
    sys.exit(f"release_deb.py: {msg}")


def git(*args, cwd=REPO):
    r = subprocess.run(["git", "-C", str(cwd), *args], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def repository(project):
    """owner/name of the project's repository: the submodule's URL, relative to fw's origin"""
    url = git("config", "-f", ".gitmodules", "--get", f"submodule.fw/examples/{project}.url")
    if not url:
        names = re.findall(r"^\s*path = fw/examples/(\S+)$", (REPO / ".gitmodules").read_text(), re.M)
        fail(f"{project} is not an example project (fw/examples/: {', '.join(names)})")
    if url.startswith("../"):
        origin = git("remote", "get-url", "origin") or fail("fw has no origin")
        owner = re.search(r"github\.com[:/]([^/]+)/", origin) or fail(f"fw's origin is not on GitHub: {origin}")
        return f"{owner.group(1)}/{url[3:].removesuffix('.git')}"
    m = re.search(r"github\.com[:/]([^/]+/[^/]+?)(?:\.git)?$", url) or fail(f"{project}'s URL is not on GitHub: {url}")
    return m.group(1)


def pinned_tag(project):
    """The release tag of the commit fw records for the project"""
    sub = REPO / "fw" / "examples" / project
    line = git("ls-tree", "HEAD", f"fw/examples/{project}") or ""
    sha = line.split()[2] if len(line.split()) > 2 else fail(f"fw records no commit for {project}")
    tags = git("tag", "--points-at", sha, cwd=sub)
    if tags is None:
        fail(f"{sub} is not checked out (git submodule update --init), or name a version: {project}@<version>")
    tags = [t for t in tags.split() if re.fullmatch(r"v\d+\.\d+\.\d+(-rc\.\d+)?", t)]
    if not tags:
        fail(
            f"fw records {project} at {sha[:7]}, which is no release (git -C {sub} fetch --tags?): "
            f"name one, {project}@<version>"
        )
    return sorted(tags, key=lambda t: ("-" not in t, t))[-1]  # a release before its pre-releases


def token():
    for var in ("GH_TOKEN", "GITHUB_TOKEN"):
        if os.environ.get(var):
            return os.environ[var]
    if shutil.which("gh"):
        r = subprocess.run(["gh", "auth", "token"], capture_output=True, text=True)
        if r.returncode == 0 and r.stdout.strip():
            return r.stdout.strip()
    return None  # the repositories are public


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def get(url, tok, accept="application/vnd.github+json"):
    """GitHub's answer to url. An asset answers with a redirect to its storage: followed without the token"""
    headers = {"Accept": accept, "X-GitHub-Api-Version": "2022-11-28", "User-Agent": "fw-ui-lab"}
    if tok:
        headers["Authorization"] = f"Bearer {tok}"
    req = urllib.request.Request(url, headers=headers)
    try:
        with urllib.request.build_opener(NoRedirect).open(req, timeout=60) as r:
            return r.read()
    except urllib.error.HTTPError as e:
        if e.code in (301, 302, 303, 307, 308) and e.headers.get("Location"):
            where = urllib.parse.urljoin(url, e.headers["Location"])
            plain = urllib.request.Request(where, headers={"User-Agent": "fw-ui-lab"})
            with urllib.request.urlopen(plain, timeout=300) as r:
                return r.read()
        if e.code == 404:
            return None
        if e.code in (401, 403):
            fail(
                f"GitHub refused the request ({e.code}): "
                + (
                    "the token in GH_TOKEN/GITHUB_TOKEN/gh may be expired; unset it and try again"
                    if tok
                    else "rate limit? set GH_TOKEN, or try again later"
                )
            )
        fail(f"GitHub answered {e.code} for {url}")
    except urllib.error.URLError as e:
        fail(f"cannot reach {url}: {e.reason}")


def main():
    if len(sys.argv) != 4:
        fail("usage: release_deb.py <project>[@<version>] <amd64|arm64> <cache folder>")
    target, arch, cache = sys.argv[1], sys.argv[2], Path(sys.argv[3])
    project, _, version = target.partition("@")
    repo = repository(project)
    tag = ("v" + version.removeprefix("v")) if version else pinned_tag(project)
    if not re.fullmatch(r"v\d+\.\d+\.\d+(-rc\.\d+)?", tag):
        fail(f"{version} is no release version (0.1.0, 0.1.0-rc.2)")
    folder = cache / repo / tag

    def ours(name):
        return name.endswith(f"_{arch}.deb")

    # Kept from before, and still matching the SHA256SUMS kept with it: nothing to download
    sums_file = folder / "SHA256SUMS"
    if sums_file.is_file():
        for line in sums_file.read_text().splitlines():
            digest, _, name = line.partition("  ")
            f = folder / name
            if ours(name) and f.is_file() and hashlib.sha256(f.read_bytes()).hexdigest() == digest:
                print(f)
                return

    tok = token()
    body = get(f"{API}/repos/{repo}/releases/tags/{tag}", tok)
    if body is None:
        fail(f"{repo} has no release {tag} (or the repository is not public)")
    release = json.loads(body)
    assets = {a["name"]: a for a in release.get("assets", [])}
    debs = [n for n in assets if ours(n)]
    if len(debs) != 1:
        fail(f"{repo} {tag} has {len(debs)} .deb for {arch}: {', '.join(assets) or 'no files'}")
    if "SHA256SUMS" not in assets:
        fail(f"{repo} {tag} has no SHA256SUMS")
    sums = get(assets["SHA256SUMS"]["url"], tok, "application/octet-stream").decode()
    want = {name: digest for digest, _, name in (line.partition("  ") for line in sums.splitlines()) if name}
    name = debs[0]
    if name not in want:
        fail(f"{repo} {tag}: SHA256SUMS does not list {name}")
    data = get(assets[name]["url"], tok, "application/octet-stream")
    if data is None or hashlib.sha256(data).hexdigest() != want[name]:
        fail(f"{repo} {tag}: {name} does not match its SHA256SUMS")
    folder.mkdir(parents=True, exist_ok=True)
    (folder / name).write_bytes(data)
    sums_file.write_text(sums)
    print(folder / name)


if __name__ == "__main__":
    main()
