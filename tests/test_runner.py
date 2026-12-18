#!/usr/bin/env python3
"""Integration tests for minigo.

  run tests     examples/*.go and tests/run/*.go are compiled at -O0 and -O1, executed,
                and their stdout compared with the .out file next to them. The expected
                exit status is 0 unless the file contains a line "// expect-exit: N".
                Each program is also run with the AST interpreter (-interp), which must
                give the same output and exit status as the compiled program.
  error tests   tests/errors/*.go start with "// ERROR <line>: <message>". The compiler
                must exit with status 1 and report <message> at that line.
  dump tests    every IR dump option must succeed on every example.

usage: python tests/test_runner.py [--update]   (--update rewrites missing .out files)
"""
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
COMPILER = os.path.join(ROOT, "build", "minigo" + EXE)
WORK = os.path.join(ROOT, "build", "tests")


def run(cmd, timeout=20):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)


def text(b):
    return b.decode("utf-8", errors="replace").replace("\r\n", "\n")


def run_tests(update):
    files = sorted(glob.glob(os.path.join(ROOT, "examples", "*.go")))
    files += sorted(glob.glob(os.path.join(ROOT, "tests", "run", "*.go")))
    passed, failed = 0, []
    for path in files:
        name = os.path.splitext(os.path.basename(path))[0]
        src = open(path, encoding="utf-8").read()
        m = re.search(r"^// expect-exit: (\d+)", src, re.M)
        want_code = int(m.group(1)) if m else 0
        out_path = os.path.splitext(path)[0] + ".out"
        want = open(out_path, encoding="utf-8").read() if os.path.exists(out_path) else None

        outputs = []
        ok = True
        for level in ("-O0", "-O1"):
            exe = os.path.join(WORK, f"{name}{level}{EXE}")
            c = run([COMPILER, level, "-o", exe, path])
            if c.returncode != 0:
                failed.append(f"{name} {level}: compile failed\n{text(c.stderr)}")
                ok = False
                break
            r = run([exe])
            got = text(r.stdout)
            outputs.append(got)
            if r.returncode != want_code:
                failed.append(f"{name} {level}: exit status {r.returncode}, want {want_code}\n{text(r.stderr)}")
                ok = False
            elif want is not None and got != want:
                failed.append(f"{name} {level}: wrong output\n--- want\n{want}--- got\n{got}")
                ok = False
        if ok and len(outputs) == 2 and outputs[0] != outputs[1]:
            failed.append(f"{name}: -O0 and -O1 outputs differ")
            ok = False
        if ok:
            r = run([COMPILER, "-interp", path])
            got = text(r.stdout)
            if r.returncode != want_code:
                failed.append(f"{name} -interp: exit status {r.returncode}, want {want_code}\n{text(r.stderr)}")
                ok = False
            elif got != outputs[0]:
                failed.append(f"{name} -interp: output differs from compiled program\n--- compiled\n{outputs[0]}--- interpreted\n{got}")
                ok = False
        if ok and want is None:
            if update:
                with open(out_path, "w", encoding="utf-8", newline="\n") as f:
                    f.write(outputs[0])
                print(f"  wrote {os.path.relpath(out_path, ROOT)}")
            else:
                failed.append(f"{name}: missing {os.path.relpath(out_path, ROOT)} (run with --update)")
                ok = False
        if ok:
            passed += 1
    return passed, len(files), failed


def error_tests():
    files = sorted(glob.glob(os.path.join(ROOT, "tests", "errors", "*.go")))
    passed, failed = 0, []
    for path in files:
        name = os.path.basename(path)
        first = open(path, encoding="utf-8").readline()
        m = re.match(r"// ERROR (\d+): (.*)", first.strip())
        if not m:
            failed.append(f"{name}: missing '// ERROR <line>: <message>' header")
            continue
        line, msg = m.group(1), m.group(2)
        c = run([COMPILER, "-o", os.path.join(WORK, "err" + EXE), path])
        err = text(c.stderr)
        if c.returncode != 1:
            failed.append(f"{name}: exit status {c.returncode}, want 1\n{err}")
        elif not any(f":{line}:" in l and msg in l for l in err.splitlines()):
            failed.append(f"{name}: want '{msg}' at line {line}, got:\n{err}")
        else:
            passed += 1
    return passed, len(files), failed


def dump_tests():
    files = sorted(glob.glob(os.path.join(ROOT, "examples", "*.go")))
    modes = [["-dump-tokens"], ["-dump-ast"], ["-dump-tac"], ["-dump-cfg"], ["-dump-ssa"],
             ["-O1", "-dump-ssa"], ["-S"], ["-O1", "-S"]]
    passed, total, failed = 0, 0, []
    for path in files:
        for mode in modes:
            total += 1
            c = run([COMPILER] + mode + [path])
            if c.returncode != 0 or not c.stdout:
                failed.append(f"{os.path.basename(path)} {' '.join(mode)}: status {c.returncode}\n{text(c.stderr)}")
            else:
                passed += 1
    return passed, total, failed


def main():
    if not os.path.exists(COMPILER):
        print(f"error: {COMPILER} not found, build first (make)")
        return 1
    os.makedirs(WORK, exist_ok=True)
    update = "--update" in sys.argv
    total_failed = 0
    for title, fn in (("run", lambda: run_tests(update)), ("error", error_tests), ("dump", dump_tests)):
        p, n, failed = fn()
        total_failed += len(failed)
        print(f"{title + ' tests:':13} {p}/{n} passed")
        for f in failed:
            print("  FAIL " + f.rstrip().replace("\n", "\n       "))
    print("OK" if total_failed == 0 else f"{total_failed} failure(s)")
    return 0 if total_failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
