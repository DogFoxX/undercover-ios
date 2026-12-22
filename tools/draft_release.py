#!/usr/bin/env python3
"""Draft GitHub releases for the build-ipa workflow (.github/workflows/build-ipa.yml).

  python tools/draft_release.py check <version>         # fails if <version> has a release or tag already
  python tools/draft_release.py create <version> <ipa>  # a draft release <version>, the IPA attached

Uses the workflow's GITHUB_TOKEN, GITHUB_REPOSITORY, GITHUB_SHA and GITHUB_API_URL. The draft's
tag and title are the version (no "v"), its notes are empty, and the tag is made on the
commit that was built when the draft is published.
"""
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

API = os.environ.get("GITHUB_API_URL", "https://api.github.com")
REPO = os.environ.get("GITHUB_REPOSITORY", "")


def call(method, url, body=None, data=None, content_type="application/json", length=None):
    req = urllib.request.Request(url, method=method, data=data if data is not None else
                                 (json.dumps(body).encode() if body is not None else None))
    req.add_header("Authorization", f"Bearer {os.environ['GITHUB_TOKEN']}")
    req.add_header("Accept", "application/vnd.github+json")
    req.add_header("X-GitHub-Api-Version", "2022-11-28")
    if data is not None or body is not None:
        req.add_header("Content-Type", content_type)
    if length is not None:
        req.add_header("Content-Length", str(length))
    try:
        with urllib.request.urlopen(req) as r:
            return r.status, json.loads(r.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def releases():
    out, page = [], 1
    while True:
        status, got = call("GET", f"{API}/repos/{REPO}/releases?per_page=100&page={page}")
        if status != 200:
            raise SystemExit(f"listing releases failed ({status}): {got}")
        out += got
        if len(got) < 100:
            return out
        page += 1


def check(version):
    if any(r["tag_name"] == version for r in releases()):
        raise SystemExit(f"there is a release for {version} already (draft or published): change version.yml, "
                         "or delete that release")
    status, _ = call("GET", f"{API}/repos/{REPO}/git/ref/tags/{urllib.parse.quote(version)}")
    if status == 200:
        raise SystemExit(f"the tag {version} exists already: change version.yml, or delete the tag")
    print(f"{version} has no release or tag yet")


def create(version, ipa):
    check(version)
    status, rel = call("POST", f"{API}/repos/{REPO}/releases",
                       {"tag_name": version, "target_commitish": os.environ["GITHUB_SHA"], "name": version,
                        "body": "", "draft": True})
    if status != 201:
        raise SystemExit(f"creating the release failed ({status}): {rel}")
    upload = rel["upload_url"].split("{")[0] + "?name=" + urllib.parse.quote(os.path.basename(ipa))
    with open(ipa, "rb") as f:
        status, got = call("POST", upload, data=f, content_type="application/octet-stream",
                           length=os.path.getsize(ipa))
    if status != 201:
        raise SystemExit(f"uploading {ipa} failed ({status}): {got}")
    print(f"draft release {version}: {rel['html_url']}")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "check":
        check(sys.argv[2])
    elif len(sys.argv) == 4 and sys.argv[1] == "create":
        create(sys.argv[2], sys.argv[3])
    else:
        raise SystemExit(__doc__)
