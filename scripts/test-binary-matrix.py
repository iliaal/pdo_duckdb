#!/usr/bin/env python3
"""Verify binary-matrix.py keeps Linux+Windows and macOS archive sets separate."""

import json, subprocess, sys, tempfile
from pathlib import Path

MATRIX = Path(__file__).resolve().parent / "binary-matrix.py"
VERSION = "0.10.3"


def run_matrix(*args, expect_ok=True):
    res = subprocess.run([sys.executable, str(MATRIX), *map(str, args)], capture_output=True, text=True)
    assert (res.returncode == 0) is expect_ok, f"args={args} rc={res.returncode}\n{res.stdout}{res.stderr}"
    return res

def pkg(t):
    s = "-zts" if t["ts"] == "zts" else ""
    return f"php_pdo_duckdb-{VERSION}_php{t['php']}-{t['arch']}-{t['os']}-{t['libc']}{s}.zip"


all_t = json.loads(run_matrix("matrix").stdout)["include"]
lin_t = json.loads(run_matrix("matrix", "--os", "linux").stdout)["include"]
mac_t = json.loads(run_matrix("matrix", "--os", "darwin").stdout)["include"]
assert len(lin_t) == 30 and len(mac_t) == 10 and len(all_t) == 40
assert {t["os"] for t in lin_t} == {"linux"} and {t["os"] for t in mac_t} == {"darwin"}
assert sorted(json.loads(run_matrix("engines", "--os", "linux").stdout)["asset"]
              + json.loads(run_matrix("engines", "--os", "darwin").stdout)["asset"]) == json.loads(run_matrix("engines").stdout)["asset"]

lin_names = [pkg(t) for t in lin_t]
mac_names = [pkg(t) for t in mac_t]
win_names = [f"php_pdo_duckdb-{VERSION}-{p}-{ts}-vs{v}-x86_64.zip"
             for p, v in (("8.2", "16"), ("8.3", "16"), ("8.4", "17"), ("8.5", "17"), ("8.6", "18"))
             for ts in ("nts", "ts")]

with tempfile.TemporaryDirectory(prefix="pdo-duckdb-matrix-") as tmp:
    lw, mac = Path(tmp) / "lw", Path(tmp) / "mac"
    lw.mkdir(), mac.mkdir()
    for n in lin_names + win_names: (lw / n).write_bytes(b"zip")
    for n in mac_names: (mac / n).write_bytes(b"zip")
    run_matrix("verify-archives", "--directory", lw, "--version", VERSION, "--set", "linux-windows")
    run_matrix("verify-archives", "--directory", mac, "--version", VERSION, "--set", "darwin")
    (lw / lin_names[0]).unlink()
    run_matrix("verify-archives", "--directory", lw, "--version", VERSION, "--set", "linux-windows", expect_ok=False)
    (lw / lin_names[0]).write_bytes(b"zip")
    (lw / mac_names[0]).write_bytes(b"zip")
    run_matrix("verify-archives", "--directory", lw, "--version", VERSION, "--set", "linux-windows", expect_ok=False)
    (mac / mac_names[0]).unlink()
    run_matrix("verify-archives", "--directory", mac, "--version", VERSION, "--set", "darwin", expect_ok=False)
print("binary-matrix split tests passed")
