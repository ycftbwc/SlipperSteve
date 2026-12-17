#!/usr/bin/env python3
"""Wait for GitHub Actions CI run for HEAD (or --sha) and download the built binary."""

import argparse
import hashlib
import io
import json
import os
import stat
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

REPO = "ycftbwc/SlipperSteve"
ARTIFACT_NAME = "slippersteve-linux-goldmont-plus"


class StripAuthRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new_req = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new_req is not None:
            for k in list(new_req.headers.keys()):
                if k.lower() == "authorization":
                    new_req.remove_header(k)
            for k in list(new_req.unredirected_hdrs.keys()):
                if k.lower() == "authorization":
                    del new_req.unredirected_hdrs[k]
        return new_req


OPENER = urllib.request.build_opener(StripAuthRedirectHandler())


def get_github_token() -> str:
    env_tok = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if env_tok:
        return env_tok.strip()
    proc = subprocess.run(
        ["git", "credential", "fill"],
        input="protocol=https\nhost=github.com\n\n",
        text=True,
        capture_output=True,
        check=True,
    )
    for line in proc.stdout.splitlines():
        if line.startswith("password="):
            return line.split("=", 1)[1].strip()
    raise RuntimeError("No GitHub token found via env or git credential fill")


def gh_request(url: str, token: str, accept: str = "application/vnd.github+json") -> bytes:
    req = urllib.request.Request(
        url,
        headers={
            "Authorization": f"Bearer {token}",
            "Accept": accept,
            "User-Agent": "SlipperSteve-ci-fetch",
            "X-GitHub-Api-Version": "2022-11-28",
        },
    )
    with OPENER.open(req, timeout=60) as resp:
        return resp.read()


def gh_json(url: str, token: str) -> dict:
    return json.loads(gh_request(url, token).decode("utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sha", default="")
    parser.add_argument("--out", default="bin/slippersteve")
    parser.add_argument("--timeout", type=int, default=600)
    args = parser.parse_args()

    sha = args.sha.strip()
    if not sha:
        sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()

    token = get_github_token()
    deadline = time.monotonic() + args.timeout
    run_info = None
    last_status = None

    print(f"Waiting for GitHub Actions run for {REPO} @ {sha[:12]}...")
    while time.monotonic() < deadline:
        data = gh_json(
            f"https://api.github.com/repos/{REPO}/actions/runs?head_sha={sha}&per_page=10",
            token,
        )
        runs = data.get("workflow_runs", [])
        if runs:
            # Pick most recent run for this SHA
            run_info = runs[0]
            status = run_info.get("status")
            conclusion = run_info.get("conclusion")
            if status != last_status:
                print(f"  Run {run_info['id']} ({run_info.get('name')}): status={status} url={run_info.get('html_url')}")
                last_status = status
            if status == "completed":
                print(f"  Completed with conclusion={conclusion}")
                break
        time.sleep(5)
    else:
        print("ERROR: Timed out waiting for GitHub Actions run", file=sys.stderr)
        return 2

    run_id = run_info["id"]
    if run_info.get("conclusion") != "success":
        print(f"CI failed (conclusion={run_info.get('conclusion')}). Fetching job logs...", file=sys.stderr)
        jobs = gh_json(f"https://api.github.com/repos/{REPO}/actions/runs/{run_id}/jobs", token).get("jobs", [])
        for job in jobs:
            print(f"  Job '{job['name']}': conclusion={job.get('conclusion')}", file=sys.stderr)
            if job.get("conclusion") != "success":
                try:
                    raw_log = gh_request(
                        f"https://api.github.com/repos/{REPO}/actions/jobs/{job['id']}/logs",
                        token,
                        accept="application/octet-stream",
                    ).decode("utf-8", "replace")
                    tail = "\n".join(raw_log.splitlines()[-120:])
                    print(f"--- Log tail for {job['name']} ---\n{tail}\n--- End log ---", file=sys.stderr)
                except Exception as exc:
                    print(f"  Could not download log for job {job['id']}: {exc}", file=sys.stderr)
        return 1

    artifacts = gh_json(f"https://api.github.com/repos/{REPO}/actions/runs/{run_id}/artifacts", token).get("artifacts", [])
    target = None
    for art in artifacts:
        if art.get("name") == ARTIFACT_NAME and not art.get("expired", False):
            target = art
            break
    if target is None:
        print(f"ERROR: Artifact '{ARTIFACT_NAME}' not found in run {run_id}", file=sys.stderr)
        return 1

    print(f"Downloading artifact '{ARTIFACT_NAME}' ({target.get('size_in_bytes')} B compressed)...")
    zip_bytes = gh_request(target["archive_download_url"], token, accept="application/octet-stream")

    out_dir = os.path.dirname(args.out)
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)

    extracted = False
    with zipfile.ZipFile(io.BytesIO(zip_bytes)) as zf:
        for info in zf.infolist():
            if os.path.basename(info.filename) == "slippersteve":
                data = zf.read(info.filename)
                tmp_path = args.out + ".tmp"
                with open(tmp_path, "wb") as f:
                    f.write(data)
                os.chmod(tmp_path, os.stat(tmp_path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
                os.replace(tmp_path, args.out)
                sha256 = hashlib.sha256(data).hexdigest()
                print(f"Saved {args.out} ({len(data)} bytes, sha256={sha256})")
                extracted = True
                break

    if not extracted:
        print("ERROR: 'slippersteve' binary not found inside artifact zip", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
