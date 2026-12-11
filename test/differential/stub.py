#!/usr/bin/python3
"""A stand-in for an external tool rtk runs, for differential testing.

Installed (as a symlink) under the tool's name in a directory placed first on
PATH. What it does depends on RTK_DIFF_MODE:

  record  run the real tool (found on RTK_DIFF_REAL_PATH) with the same argv,
          stdin and environment, pass its output through, and store
          {argv, stdin, stdout, stderr, exit} in RTK_DIFF_STORE under a key
          made of the tool name, argv and stdin.
  replay  look the invocation up in RTK_DIFF_STORE and reproduce it byte for
          byte; an invocation that was never recorded prints a marker and
          exits 127, so a binary that runs a tool differently shows up as a
          difference instead of reaching the real tool.

Every invocation, in both modes, is appended to RTK_DIFF_LOG as one JSON
line, so the argv each binary handed each tool can be compared too.
"""
import hashlib
import json
import os
import subprocess
import sys


def key_of(tool, argv, stdin):
    h = hashlib.sha256()
    h.update(json.dumps([tool, argv]).encode())
    h.update(b"\0")
    h.update(stdin)
    return h.hexdigest()[:32]


def real_tool(tool):
    for d in os.environ.get("RTK_DIFF_REAL_PATH", "").split(":"):
        p = os.path.join(d, tool)
        if d and os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return None


def main():
    tool = os.path.basename(sys.argv[0])
    argv = sys.argv[1:]
    mode = os.environ["RTK_DIFF_MODE"]
    store = os.environ["RTK_DIFF_STORE"]
    # The harness runs rtk with stdin from a file or /dev/null, so whatever
    # the tool inherits reaches EOF.
    stdin = b"" if os.isatty(0) else sys.stdin.buffer.read()
    k = key_of(tool, argv, stdin)
    path = os.path.join(store, k + ".json")
    with open(os.environ["RTK_DIFF_LOG"], "a") as log:
        log.write(json.dumps({"tool": tool, "argv": argv}) + "\n")

    if mode == "record":
        real = real_tool(tool)
        if real is None:
            # Recorded like any other answer, so a replay reproduces it.
            rec = {"tool": tool, "argv": argv, "stdin": stdin.decode("latin-1"), "stdout": "",
                   "stderr": f"stub: {tool} not installed\n", "exit": 127}
        else:
            env = dict(os.environ)
            env["PATH"] = os.environ["RTK_DIFF_REAL_PATH"]
            r = subprocess.run([real] + argv, input=stdin, capture_output=True, env=env)
            rec = {"tool": tool, "argv": argv, "stdin": stdin.decode("latin-1"),
                   "stdout": r.stdout.decode("latin-1"), "stderr": r.stderr.decode("latin-1"),
                   "exit": r.returncode}
        with open(path, "w") as f:
            json.dump(rec, f)
    else:
        if not os.path.exists(path):
            sys.stderr.write(f"stub: UNRECORDED {tool} {json.dumps(argv)}\n")
            sys.exit(127)
        with open(path) as f:
            rec = json.load(f)
    sys.stdout.buffer.write(rec["stdout"].encode("latin-1"))
    sys.stdout.flush()
    sys.stderr.buffer.write(rec["stderr"].encode("latin-1"))
    sys.stderr.flush()
    code = rec["exit"]
    if code < 0:
        os.kill(os.getpid(), -code)
    sys.exit(code)


if __name__ == "__main__":
    main()
