"""Собирает tests/unit/test_rfc2217.c с app/src/rfc2217.c на ПК и запускает."""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]


def test_rfc2217_unit(tmp_path):
    cc = shutil.which("gcc") or shutil.which("cc")
    if cc is None:
        pytest.skip("нет gcc")
    exe = tmp_path / "test_rfc2217"
    build = subprocess.run(
        [cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-I", str(ROOT / "app/include"),
         str(ROOT / "app/src/rfc2217.c"),
         str(ROOT / "tests/unit/test_rfc2217.c"),
         "-o", str(exe)],
        capture_output=True, text=True)
    assert build.returncode == 0, build.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
    assert run.returncode == 0, run.stdout + run.stderr
    assert "all tests passed" in run.stdout
