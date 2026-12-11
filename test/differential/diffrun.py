#!/usr/bin/python3
"""Differential test of two rtk builds: the Rust reference and the C++ port.

  diffrun.py record  --rtk RUST_RTK  --corpus corpus.txt --cases DIR --workdir REPO
  diffrun.py compare --rtk CPP_RTK   --cases DIR --workdir REPO [--only N,M]
  diffrun.py rewrite --rtk RUST_RTK --rtk2 CPP_RTK --corpus FILE

record: for every command line of the corpus, ask the reference rtk for its
rewrite (`rtk rewrite -- CMD`), then run what comes back (the rewrite, or the
command itself when there is none) with `sh -c` in WORKDIR, with every
external tool rtk may run replaced by stub.py in record mode. Stored per case:
the rewrite and its exit code, rtk's stdout, stderr and exit code, the
invocations the tools received, and the tools' recorded outputs.

compare: replay every case with the candidate rtk, the tools answering from
the recording, and report each case where the rewrite, stdout, stderr, exit
code or tool invocations differ. Exit status is the number of differing cases.

rewrite: only compare `rtk rewrite --` answers of two binaries over a corpus.

Each run gets a fresh HOME, XDG dirs and rtk databases, TZ=UTC, LC_ALL=C.UTF-8,
so nothing on this machine reaches either binary; the scratch directory path
is replaced by "$SCRATCH" before comparing.

`cases/` and `rewrite_expected.jsonl` are committed: they are the recorded
answers, so `compare --cases cases` and `rewrite --expect
rewrite_expected.jsonl` keep checking this build against the Rust reference
after that reference is gone. `workdir/` is the tree the corpus was recorded
against — the cases replay from it because every external tool's output comes
from the recording, not from the filesystem.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
STUB = os.path.join(HERE, "stub.py")

# Every program rtk runs by name (src/**/*.rs) and the first words of the TOML
# filters' match_command patterns. Not stubbed: the shell and the trivial
# utilities the harness and the stub themselves need.
TOOLS = """
ast-grep aws biome bun bundle bunx cargo cat ctest curl deno docker dotnet ecs find gh git glab go
golangci-lint gradle gradlew mvn mvnd mypy next ng nix npx npm paratest pest php phpstan phpunit pint
pnpm prettier prisma psql pytest rake rg rspec rubocop ruff sbt sqlfluff tree uv vitest wc wget yarn
grep ls kubectl oc tsc eslint jest playwright pip pip3 golangci tail head
ansible-playbook basedpyright brew composer df du fail2ban-client gcc g++ gcloud hadolint helm
iptables jira jj jq just liquibase make markdownlint mise mix nx ollama oxlint ping pio poetry
pre-commit ps pulumi quarto rsync shellcheck shopify skopeo sops java ssh stat swift systemctl task
terraform tofu trunk turbo ty xcodebuild yadm yamllint fd env diff
""".split()


def scratch_env(scratch, bin_dir, stub_dir, mode, store, log):
    home = os.path.join(scratch, "home")
    os.makedirs(home, exist_ok=True)
    real_path = os.environ["PATH"]
    return {
        "HOME": home,
        "XDG_CONFIG_HOME": os.path.join(home, ".config"),
        "XDG_DATA_HOME": os.path.join(home, ".local", "share"),
        "XDG_CACHE_HOME": os.path.join(home, ".cache"),
        "RTK_DB_PATH": os.path.join(scratch, "history.db"),
        "RTK_RECALL_DB": os.path.join(scratch, "recall.db"),
        "RTK_TEE_DIR": os.path.join(scratch, "tee"),
        "PATH": f"{bin_dir}:{stub_dir}:{real_path}",
        "TZ": "UTC",
        "LC_ALL": "C.UTF-8",
        "LANG": "C.UTF-8",
        "TERM": "dumb",
        "RTK_DIFF_MODE": mode,
        "RTK_DIFF_STORE": store,
        "RTK_DIFF_LOG": log,
        "RTK_DIFF_REAL_PATH": real_path,
        "GIT_CONFIG_NOSYSTEM": "1",
        # The toolchains stay the machine's: only rtk's own state is isolated.
        "RUSTUP_HOME": os.environ.get("RUSTUP_HOME", os.path.expanduser("~/.rustup")),
        "CARGO_HOME": os.environ.get("CARGO_HOME", os.path.expanduser("~/.cargo")),
    }


def make_dirs(scratch, rtk):
    bin_dir = os.path.join(scratch, "bin")
    stub_dir = os.path.join(scratch, "stubs")
    os.makedirs(bin_dir)
    os.makedirs(stub_dir)
    os.symlink(os.path.abspath(rtk), os.path.join(bin_dir, "rtk"))
    for t in TOOLS:
        os.symlink(STUB, os.path.join(stub_dir, t))
    return bin_dir, stub_dir


def run_case(rtk, cmd, workdir, mode, store):
    scratch = tempfile.mkdtemp(prefix="rtk-diff-")
    try:
        bin_dir, stub_dir = make_dirs(scratch, rtk)
        log = os.path.join(scratch, "tools.log")
        open(log, "w").close()
        env = scratch_env(scratch, bin_dir, stub_dir, mode, store, log)
        rw = subprocess.run([os.path.join(bin_dir, "rtk"), "rewrite", "--", cmd], env=env,
                            cwd=workdir, capture_output=True, stdin=subprocess.DEVNULL, timeout=60)
        rewrite = rw.stdout.decode("utf-8", "replace")
        to_run = rewrite.strip() if rw.returncode == 0 and rewrite.strip() else cmd
        r = subprocess.run(["/bin/sh", "-c", to_run], env=env, cwd=workdir, capture_output=True,
                           stdin=subprocess.DEVNULL, timeout=300)
        with open(log) as f:
            tools = [json.loads(l) for l in f if l.strip()]

        def norm(b):
            return b.decode("utf-8", "replace").replace(scratch, "$SCRATCH")

        return {"cmd": cmd, "rewrite": rewrite, "rewrite_exit": rw.returncode, "ran": to_run,
                "stdout": norm(r.stdout), "stderr": norm(r.stderr), "exit": r.returncode,
                "tools": tools}
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


def read_corpus(path):
    """One command per line, or one JSON string per line in a .jsonl file (for
    commands that hold newlines)."""
    with open(path) as f:
        if path.endswith(".jsonl"):
            return [json.loads(l) for l in f if l.strip()]
        return [l.rstrip("\n") for l in f if l.strip() and not l.startswith("#")]


def cmd_record(a):
    os.makedirs(a.cases, exist_ok=True)
    store = os.path.join(os.path.abspath(a.cases), "tools")
    os.makedirs(store, exist_ok=True)
    cases = []
    for i, cmd in enumerate(read_corpus(a.corpus)):
        res = run_case(a.rtk, cmd, a.workdir, "record", store)
        cases.append(res)
        print(f"[{i}] exit={res['exit']} {cmd}", file=sys.stderr)
    with open(os.path.join(a.cases, "cases.json"), "w") as f:
        json.dump(cases, f, indent=1)


def cmd_compare(a):
    store = os.path.join(os.path.abspath(a.cases), "tools")
    with open(os.path.join(a.cases, "cases.json")) as f:
        cases = json.load(f)
    only = {int(x) for x in a.only.split(",")} if a.only else None
    bad = 0
    for i, exp in enumerate(cases):
        if only is not None and i not in only:
            continue
        got = run_case(a.rtk, exp["cmd"], a.workdir, "replay", store)
        diffs = [k for k in ("rewrite", "rewrite_exit", "stdout", "stderr", "exit", "tools") if got[k] != exp[k]]
        if diffs:
            bad += 1
            print(f"DIFF [{i}] {exp['cmd']}: {', '.join(diffs)}")
            if a.verbose:
                for k in diffs:
                    print(f"  --- {k} expected:\n{exp[k]}\n  --- {k} got:\n{got[k]}")
    print(f"{len(cases) if only is None else len(only)} cases, {bad} differ")
    sys.exit(min(bad, 255))


def rewrite_answer(binary, cmd, env):
    r = subprocess.run([binary, "rewrite", "--", cmd], env=env, capture_output=True,
                       stdin=subprocess.DEVNULL)
    return {"command": cmd, "exit": r.returncode,
            "stdout": r.stdout.decode("utf-8", "surrogateescape")}


def cmd_rewrite(a):
    """Compare two builds on the corpus, or record one build's answers.

    `--write-expect FILE` stores this build's answer per command; `--expect FILE`
    compares against answers recorded earlier. The file is what keeps the check
    meaningful after the Rust reference is gone: the expectations travel with
    the repository instead of with the oracle binary.
    """
    env = {"PATH": os.environ["PATH"], "HOME": tempfile.mkdtemp(prefix="rtk-rw-"), "LC_ALL": "C.UTF-8"}
    if a.write_expect:
        corpus = read_corpus(a.corpus)
        with open(a.write_expect, "w") as out:
            for cmd in corpus:
                out.write(json.dumps(rewrite_answer(a.rtk, cmd, env), ensure_ascii=False) + "\n")
        print(f"{len(corpus)} answers written to {a.write_expect}")
        return
    if a.expect:
        with open(a.expect) as f:
            expected = [json.loads(line) for line in f if line.strip()]
        bad = 0
        for want in expected:
            got = rewrite_answer(a.rtk, want["command"], env)
            if (got["exit"], got["stdout"]) != (want["exit"], want["stdout"]):
                bad += 1
                print(f"DIFF {want['command']!r}: {(want['exit'], want['stdout'])!r} vs "
                      f"{(got['exit'], got['stdout'])!r}")
        print(f"{len(expected)} commands, {bad} differ")
        sys.exit(min(bad, 255))
    corpus = read_corpus(a.corpus)
    bad = 0
    for cmd in corpus:
        outs = []
        for b in (a.rtk, a.rtk2):
            r = subprocess.run([b, "rewrite", "--", cmd], env=env, capture_output=True,
                               stdin=subprocess.DEVNULL)
            outs.append((r.returncode, r.stdout))
        if outs[0] != outs[1]:
            bad += 1
            print(f"DIFF {cmd!r}: {outs[0]} vs {outs[1]}")
    print(f"{len(corpus)} commands, {bad} differ")
    sys.exit(min(bad, 255))


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("--rtk", required=True)
    r.add_argument("--corpus", required=True)
    r.add_argument("--cases", required=True)
    r.add_argument("--workdir", required=True)
    w = sub.add_parser("rewrite")
    w.add_argument("--rtk", required=True)
    w.add_argument("--rtk2")
    w.add_argument("--corpus")
    w.add_argument("--write-expect")
    w.add_argument("--expect")
    c = sub.add_parser("compare")
    c.add_argument("--rtk", required=True)
    c.add_argument("--cases", required=True)
    c.add_argument("--workdir", required=True)
    c.add_argument("--only")
    c.add_argument("-v", "--verbose", action="store_true")
    a = p.parse_args()
    {"record": cmd_record, "compare": cmd_compare, "rewrite": cmd_rewrite}[a.cmd](a)


if __name__ == "__main__":
    main()
