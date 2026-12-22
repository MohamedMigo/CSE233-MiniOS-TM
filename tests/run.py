"""Run both suites away from user logs and reports."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
for suite in ("test_phase2.py", "test_phase3.py"):
    with tempfile.TemporaryDirectory() as folder:
        temp = Path(folder)
        shutil.copy2(root / "minios_tm", temp)
        shutil.copytree(root / "examples", temp / "examples")
        subprocess.run([sys.executable, str(root / "tests" / suite)], cwd=temp, check=True)
