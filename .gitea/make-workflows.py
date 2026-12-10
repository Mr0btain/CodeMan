#!/usr/bin/env python3
"""Makes .gitea/workflows from .github/workflows, so Gitea Actions runs the same CI and releases.

    .gitea/make-workflows.py           writes .gitea/workflows/ci.yml and release.yml
    .gitea/make-workflows.py --check   fails if they aren't what this would write (GitHub's CI runs this)

Edit the GitHub workflows, then run this. What it changes for Gitea:

- Each build target in a matrix becomes a job of its own that runs only if the repository variable CI_<TARGET> isn't
  "false", on the runner label CI_<TARGET>_RUNNER (default: GitHub's label). A target with no runner would otherwise
  wait in the queue forever. Targets: LINUX_X64, LINUX_ARM64, MACOS, WINDOWS_X64, WINDOWS_ARM64.
- The release's jobs have runner variables of their own, CI_RELEASE_<TARGET>_RUNNER and CI_RELEASE_RUNNER, and never
  fall back to CI's: CI builds pull requests, whose code could leave something behind on a self-hosted runner for
  the next job, and the release's jobs hold the signing keys and the token that publishes.
- Actions are named by full URL, as a Gitea instance may not default to GitHub; artifacts go through
  christopherHX/gitea-upload-artifact and gitea-download-artifact, as GitHub's v4 refuses to run on Gitea.
- hashFiles() isn't supported in Gitea's expressions: conditions on it are dropped (the steps check for the file
  themselves), and the tool cache's key is hashed in a step.
- The job summary is GitHub's, so the benchmark table is given one only when $GITHUB_STEP_SUMMARY is set.
- concurrency and permissions, which Gitea ignores, are left out.
- The release is made with Gitea's API (secrets.RELEASE_TOKEN, else the job's token) rather than the gh tool.

Needs PyYAML (python3-yaml), which GitHub's Ubuntu runners have.
"""

import argparse
import copy
import pathlib
import re
import sys

import yaml

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCE = ROOT / ".github" / "workflows"
TARGET = ROOT / ".gitea" / "workflows"

# A matrix entry's name, to its variable's name and job id
TARGETS = {
    "Linux x64": "LINUX_X64",
    "Linux arm64": "LINUX_ARM64",
    "macOS universal": "MACOS",
    "macOS": "MACOS",
    "Windows x64": "WINDOWS_X64",
    "Windows arm64": "WINDOWS_ARM64",
}

# GitHub's own actions keep the ref GitHub's workflows give them (a commit where they pin one), by full URL, since
# Gitea may mirror them from elsewhere. The artifact actions are a third party's: pinned to a commit, as their v4
# is a branch that can move, and the release job runs them next to the token that publishes releases
UPLOAD_ARTIFACT = "https://github.com/christopherHX/gitea-upload-artifact@81f940d004763f986ba3582c007fd842dd5cb0d7"  # v4 branch, 2026-12
DOWNLOAD_ARTIFACT = "https://github.com/christopherHX/gitea-download-artifact@75635f32b4c1c41c4b3d64e8f85210112ed4c9c7"  # v4 branch, 2026-12
ACTIONS = [
    (r"^actions/(checkout|cache/restore|cache/save|cache)@.*", None),
    (r"^actions/upload-artifact@.*", UPLOAD_ARTIFACT),
    (r"^actions/download-artifact@.*", DOWNLOAD_ARTIFACT),
]

HEADER = """\
# Made by .gitea/make-workflows.py from .github/workflows/{name}: edit that, then run the script.
#
# Gitea Actions runs this instead of GitHub's (Gitea reads .gitea/workflows when it exists). Each build target is a
# job that runs unless its repository variable is "false", on the runner its _RUNNER variable names:
#   CI_LINUX_X64, CI_LINUX_ARM64, CI_MACOS, CI_WINDOWS_X64, CI_WINDOWS_ARM64     ("false" turns one off)
#   CI_LINUX_X64_RUNNER, ... (one per target, for CI)                             (a runner label; GitHub's by default)
#   CI_RELEASE_LINUX_X64_RUNNER, ... (one per target, for releases)               (never CI's: CI builds pull requests)
#   CI_RELEASE_RUNNER                     (where the release is made; GitHub's label by default)
# Set them in the repository's Settings > Actions > Variables. See docs/DEVELOPING.md.
"""


def substitute(value, matrix):
    """[value] with ${{ matrix.x }} replaced by the entry's x, all the way down"""
    if isinstance(value, str):
        def replace(m):
            return str(matrix.get(m.group(1), m.group(0)))
        return re.sub(r"\$\{\{\s*matrix\.([A-Za-z_]+)\s*\}\}", replace, value)
    if isinstance(value, list):
        return [substitute(v, matrix) for v in value]
    if isinstance(value, dict):
        return {k: substitute(v, matrix) for k, v in value.items()}
    return value


def gitea_steps(steps):
    out = []
    for step in steps:
        if step.get("name") == "Gitea workflows are up to date":
            continue  # GitHub's check on this script; nothing to check here
        step = copy.deepcopy(step)
        if "uses" in step:
            for pattern, url in ACTIONS:
                if re.match(pattern, step["uses"]):
                    step["uses"] = url or "https://github.com/" + step["uses"]
                    break
            else:
                raise SystemExit(f"make-workflows: no Gitea equivalent for {step['uses']}")
        if "if" in step and "hashFiles(" in step["if"]:
            # "... && hashFiles('x') != ''": keep the rest; the step finds out about the file itself
            step["if"] = re.sub(r"\s*&&\s*hashFiles\([^)]*\)\s*!=\s*''", "", step["if"])
            if "hashFiles(" in step["if"]:
                raise SystemExit(f"make-workflows: can't drop hashFiles from: {step['if']}")
        if "run" in step:
            step["run"] = step["run"].replace(
                '--summary "$GITHUB_STEP_SUMMARY"', '${GITHUB_STEP_SUMMARY:+--summary "$GITHUB_STEP_SUMMARY"}')
            if step["run"].startswith("mkdir -p bench-baseline && cp out/bench.json"):
                step["run"] = "if [[ -f out/bench.json ]]; then " + step["run"] + "; fi"
        key = step.get("with", {}).get("key", "")
        if "hashFiles(" in key:
            # The key's hash, made in a step: same files, same key
            files = re.search(r"hashFiles\(([^)]*)\)", key).group(1)
            names = " ".join(re.findall(r"'([^']*)'", files))
            out.append({
                "name": "Cache key",
                "shell": "bash",
                "run": f'echo "FILES_HASH=$(cat {names} | sha256sum | cut -c1-16)" >> "$GITHUB_ENV"',
            })
            step["with"]["key"] = re.sub(r"\$\{\{\s*hashFiles\([^)]*\)\s*\}\}", "${{ env.FILES_HASH }}", key)
        out.append(step)
    return out


def expand(job_id, job, release):
    """A job, or one job per target when it has a matrix"""
    matrix = job.get("strategy", {}).get("matrix", {}).get("include")
    if not matrix:
        job = copy.deepcopy(job)
        job.pop("permissions", None)
        job["steps"] = gitea_steps(job["steps"])
        # A job of its own (the release) runs on CI_RELEASE_RUNNER, never on CI's runners
        if str(job.get("runs-on", "")).startswith("ubuntu"):
            job["runs-on"] = f"${{{{ vars.CI_RELEASE_RUNNER || '{job['runs-on']}' }}}}"
        return {job_id: job}
    jobs = {}
    for entry in matrix:
        key = TARGETS.get(entry["name"])
        if not key:
            raise SystemExit(f"make-workflows: no variable for the target {entry['name']!r}")
        one = {k: v for k, v in job.items() if k not in ("strategy", "runs-on", "permissions")}
        one = substitute(one, entry)
        one["if"] = f"${{{{ vars.CI_{key} != 'false' }}}}"
        runner = f"CI_RELEASE_{key}_RUNNER" if release else f"CI_{key}_RUNNER"
        one["runs-on"] = f"${{{{ vars.{runner} || '{entry['runner']}' }}}}"
        one["steps"] = gitea_steps(one["steps"])
        ordered = {"name": one.pop("name"), "if": one.pop("if"), "runs-on": one.pop("runs-on")}
        ordered.update(one)
        jobs[f"{job_id}-{key.lower().replace('_', '-')}"] = ordered
    return jobs


RELEASE_STEPS = [
    {
        "uses": DOWNLOAD_ARTIFACT,
        "with": {"path": "dist", "pattern": "packages-*", "merge-multiple": True},
    },
    {"name": "Checksums", "run": "cd dist && sha256sum * > SHA256SUMS && cat SHA256SUMS"},
    {
        "name": "Release",
        "shell": "bash",
        "env": {"TOKEN": "${{ secrets.RELEASE_TOKEN || github.token }}"},
        "run": """\
tag=${GITHUB_REF#refs/tags/}
api="$GITHUB_SERVER_URL/api/v1/repos/$GITHUB_REPOSITORY"
body=$(python3 -c 'import json, sys; print(json.dumps({"tag_name": sys.argv[1], "name": "CodeMan " + sys.argv[1][1:]}))' "$tag")
id=$(curl --fail --silent --show-error -X POST -H "Authorization: token $TOKEN" -H "Content-Type: application/json" \\
  -d "$body" "$api/releases" | python3 -c 'import json, sys; print(json.load(sys.stdin)["id"])')
for file in dist/*; do
  echo "Uploading $(basename "$file")"
  curl --fail --silent --show-error -X POST -H "Authorization: token $TOKEN" \\
    -F "attachment=@$file" "$api/releases/$id/assets?name=$(basename "$file")" > /dev/null
done
""",
    },
]


def convert(name, workflow):
    out = {}
    for key, value in workflow.items():
        if key in ("concurrency", "permissions"):
            continue
        if key == "jobs":
            jobs = {}
            for job_id, job in value.items():
                jobs.update(expand(job_id, job, name == "release.yml"))
            # A job that needs a matrix job needs every target's; one turned off is skipped, which mustn't skip
            # the release, but one that failed must
            for job_id, job in list(jobs.items()):
                needs = job.get("needs")
                if not needs:
                    continue
                needs = [needs] if isinstance(needs, str) else needs
                expanded = []
                for need in needs:
                    expanded += [j for j in jobs if j == need or j.startswith(need + "-")]
                job["needs"] = expanded
                failed = " && ".join(f"needs.{j}.result != 'failure'" for j in expanded)
                condition = job.get("if", "true")
                job["if"] = f"${{{{ always() && {condition} && {failed} }}}}"
                if job_id == "release":
                    job["steps"] = RELEASE_STEPS
            value = jobs
        out[key] = value
    return out


class Dumper(yaml.SafeDumper):
    pass


def text(dumper, value):
    style = "|" if "\n" in value else None
    return dumper.represent_scalar("tag:yaml.org,2002:str", value, style=style)


Dumper.add_representer(str, text)


def render(name):
    source = yaml.safe_load((SOURCE / name).read_text())
    # YAML 1.1 reads the key "on" as true
    if True in source:
        source = {("on" if k is True else k): v for k, v in source.items()}
    converted = convert(name, source)
    body = yaml.dump(converted, Dumper=Dumper, sort_keys=False, width=120, default_flow_style=False)
    return HEADER.format(name=name) + body


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for name in ("ci.yml", "release.yml"):
        wanted = render(name)
        path = TARGET / name
        if args.check:
            if not path.exists() or path.read_text() != wanted:
                stale.append(str(path.relative_to(ROOT)))
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(wanted)
    if stale:
        print("Out of date (run .gitea/make-workflows.py): " + ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
