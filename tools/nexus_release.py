#!/usr/bin/env python3
"""Uploads a release to the Nexus Mods page, as the last step of .github/workflows/release.yml.

    python tools/nexus_release.py --tag v0.5.3 --zip dist/nexus-api-tool-0.5.3.zip
                                  [--linux dist-linux/nexus-api-tool-0.5.3-linux-x86_64.tar.gz] --notes notes.md [--dry-run]

The first upload creates the file on the page; later ones add a version of it, and the old version
moves to Old files. The page's version number follows the Windows file. The Linux tarball, when given,
is a file of its own ("Nexus API Tool (Linux)", main files, manual download only: a mod manager
has nothing to install from it). Each file's note is the release's first line (shortened to fit 255
characters) and that archive's SHA-256 (VirusTotal links are long and stay in the GitHub release notes).
The changelog comes from the
release notes: the first line, then each section heading and bullet, with Markdown stripped, except
the "Upgrading..." and "Verification" sections. The page's own text is never touched. Re-running is
safe: a version already there isn't uploaded again, and one with changelog entries gets no more.

The API key comes from NEXUS_API_KEY and is never printed. Standard library only.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

V3 = "https://api.nexusmods.com/v3"
NOTE_MAX = 255  # the longest file description Nexus takes (a longer one is refused with HTTP 422)
V1 = "https://api.nexusmods.com/v1"
GAME = "skyrimspecialedition"
MOD = "198793"
FILE_NAME = "Nexus API Tool"
LINUX_FILE_NAME = "Nexus API Tool (Linux)"
UA = "wham-nexus-api-tool-release/1.0"
SKIP_SECTIONS = ("upgrading", "verification")


def key() -> str:
    k = os.environ.get("NEXUS_API_KEY", "").strip()
    if not k:
        raise SystemExit("NEXUS_API_KEY is not set")
    return k


def call(method: str, url: str, body: dict | None = None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, method=method, headers={
        "apikey": key(), "Accept": "application/json", "User-Agent": UA,
        **({"Content-Type": "application/json"} if data is not None else {})})
    try:
        with urllib.request.urlopen(req, timeout=120) as r:
            raw = r.read()
            return json.loads(raw) if raw else None
    except urllib.error.HTTPError as e:
        raise SystemExit(f"{method} {url} -> HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:1500]}")


def put_file(url: str, data: bytes, filename: str, md5_raw: bytes) -> None:
    # The presigned URL signs all three headers; urllib's default Content-Type breaks it.
    req = urllib.request.Request(url, data=data, method="PUT", headers={
        "Content-Disposition": f'attachment; filename="{filename}"',
        "Content-MD5": base64.b64encode(md5_raw).decode(),
        "Content-Type": "application/octet-stream",
        "Content-Length": str(len(data))})
    for attempt in range(1, 6):
        try:
            with urllib.request.urlopen(req, timeout=600):
                return
        except urllib.error.HTTPError as e:
            raise SystemExit(f"PUT presigned -> HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:800]}")
        except urllib.error.URLError as e:      # the storage host sometimes drops the connection mid-send
            if attempt == 5:
                raise
            print(f"PUT attempt {attempt} failed ({e.reason}); retrying", flush=True)
            time.sleep(5 * attempt)


def plain(md: str) -> str:
    """Markdown inline -> plain text: [text](url) -> text, drop ** and backticks."""
    md = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", md)
    return md.replace("**", "").replace("`", "").strip()


def parse_notes(body: str) -> tuple[str, list[str]]:
    lines = body.replace("\r\n", "\n").split("\n")
    summary = next((plain(ln) for ln in lines if ln.strip() and not ln.startswith("#")), "")
    if not summary:
        raise SystemExit("release notes have no summary line")
    out, keep = [summary], False
    for ln in lines:
        s = ln.strip()
        if s.startswith("## "):
            heading = plain(s[3:])
            keep = not heading.lower().startswith(SKIP_SECTIONS)
            if keep:
                out.append(heading)
        elif keep and s.startswith(("- ", "* ")):
            out.append(plain(s[2:]))
        elif keep and s:
            out.append(plain(s))
    return summary, out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tag", required=True, help="release tag, e.g. v0.90")
    ap.add_argument("--zip", required=True, type=Path, help="the release zip, uploaded unchanged")
    ap.add_argument("--linux", type=Path, help="the Linux tar.gz, uploaded unchanged as a file of its own")
    ap.add_argument("--notes", required=True, type=Path, help="the release notes (Markdown)")
    ap.add_argument("--dry-run", action="store_true", help="read only: show what would be uploaded")
    a = ap.parse_args()

    version = a.tag[1:] if a.tag.startswith("v") else a.tag
    summary, changelog = parse_notes(a.notes.read_text(encoding="utf-8"))

    def note_for(kind: str, sha: str) -> str:
        tail = f" SHA-256 of this {kind}: {sha}."
        if len(summary) + len(tail) <= NOTE_MAX:
            return summary + tail
        # Nexus refuses a longer file description: shorten the summary at a word, keep the SHA-256 whole.
        short = summary[:NOTE_MAX - len(tail) - 3].rsplit(" ", 1)[0].rstrip(" ,;:")
        return f"{short}...{tail}"

    mod_id = call("GET", f"{V3}/games/{GAME}/mods/{MOD}")["data"]["id"]
    groups = call("GET", f"{V3}/mods/{mod_id}/files")["data"]["mod_files"]

    def group_named(name: str, lone_ok: bool):
        named = [g for g in groups if g.get("name") == name]
        if len(named) > 1:
            raise SystemExit(f"{len(named)} files are named {name!r} on the page")
        # A lone file is the Windows one under any name, so renaming the project keeps its history.
        if lone_ok and len(groups) == 1:
            named = groups
        if lone_ok and groups and not named:
            raise SystemExit(f"the page has files but none named {name!r}: {[g.get('name') for g in groups]}")
        return named[0]["id"] if named else None

    uploads = [dict(path=a.zip, name=FILE_NAME, kind="zip", group=group_named(FILE_NAME, True),
                    mm=True, page_version=True)]
    if a.linux:
        uploads.append(dict(path=a.linux, name=LINUX_FILE_NAME, kind="archive",
                            group=group_named(LINUX_FILE_NAME, False), mm=False, page_version=False))
    for u in uploads:
        u["data"] = u["path"].read_bytes()
        u["note"] = note_for(u["kind"], hashlib.sha256(u["data"]).hexdigest())
        versions = call("GET", f"{V3}/mod-files/{u['group']}/versions")["data"]["versions"] if u["group"] else []
        u["on_nexus"] = any(v["version"] == version for v in versions)
    logged = call("GET", f"{V1}/games/{GAME}/mods/{MOD}/changelogs.json") or {}
    has_log = bool(logged.get(version))

    print(f"Nexus mod {MOD} (v3 {mod_id}), version {version}")
    for u in uploads:
        print(f"{u['name']}: {'file ' + str(u['group']) if u['group'] else 'no file yet: the first upload creates it'}; "
              f"archive {u['path'].name} ({len(u['data']):,} bytes)")
        print(f"  file note: {u['note']}")
    print("changelog:" + "".join(f"\n  {ln}" for ln in changelog))
    summ = os.environ.get("GITHUB_STEP_SUMMARY")

    def report(text: str) -> None:
        print(text)
        if summ:
            with open(summ, "a", encoding="utf-8") as f:
                f.write(text + "\n")

    if a.dry_run:
        for u in uploads:
            report(f"Nexus dry run, {u['name']}: upload {'skipped, already there' if u['on_nexus'] else 'would happen'}.")
        report(f"Nexus dry run: changelog {'skipped, already there' if has_log else 'would be added'}.")
        return 0

    report("## Nexus Mods")
    # The site doesn't show entries added after a version's last page change until the
    # page next changes, so they go in first and the upload that follows is that change.
    # Each is added once: entries can't be replaced, only appended.
    added = len(changelog) if has_log else 0

    def add_changelog() -> str:
        nonlocal added
        try:
            while added < len(changelog):
                call("POST", f"{V3}/mods/{mod_id}/changelogs", {"version": version, "changelog": changelog[added]})
                added += 1
        except SystemExit as e:
            return str(e)
        return ""

    early_error = add_changelog()
    if early_error:
        print(f"The changelog wasn't accepted before the upload; trying again after it: {early_error}")
    for u in uploads:
        name, data, group = u["name"], u["data"], u["group"]
        if u["on_nexus"]:
            report(f"- {name} {version} is already on Nexus; not uploaded again.")
            continue
        md5 = hashlib.md5(data)
        up = call("POST", f"{V3}/uploads", {"size_bytes": len(data), "filename": u["path"].name, "md5": md5.hexdigest()})
        uid = up["data"]["id"]
        put_file(up["data"]["presigned_url"], data, u["path"].name, md5.digest())
        call("POST", f"{V3}/uploads/{uid}/finalise")
        for _ in range(90):
            if call("GET", f"{V3}/uploads/{uid}")["data"]["state"] == "available":
                break
            time.sleep(2)
        else:
            raise SystemExit(f"upload {uid} never became available")
        fields = {"upload_id": uid, "name": name, "version": version, "description": u["note"], "file_category": "main",
                  "show_requirements_pop_up": False, "allow_mod_manager_download": u["mm"],
                  "update_mod_version": u["page_version"]}
        if group:
            call("POST", f"{V3}/mod-files/{group}/versions", dict(fields, archive_existing_file=True))
            report(f"- Uploaded {u['path'].name} as {name} {version}; the previous version moved to Old files.")
        else:
            call("POST", f"{V3}/mod-files", dict(fields, mod_id=mod_id))
            report(f"- Created the file {name} with {u['path'].name}, version {version}.")
    late_error = add_changelog()
    if late_error:
        raise SystemExit(late_error)
    if has_log:
        report(f"- The changelog already has {version}; nothing added.")
    else:
        report(f"- Changelog: {len(changelog)} lines added for {version}.")
    report(f"- Page: https://www.nexusmods.com/{GAME}/mods/{MOD}?tab=files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
