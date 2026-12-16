"""Run local ESPHome host tests with simulated time and GPIO. No device or uploader."""
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

tests = Path(__file__).resolve().parent
root = tests.parent
with tempfile.TemporaryDirectory(prefix="crow-test-") as name:
    tmp = Path(name)
    shutil.copytree(root / "crow_alarm_panel", tmp / "crow_alarm_panel")
    (tmp / "tests").mkdir()
    shutil.copy(tests / "host.yaml", tmp / "tests")
    subprocess.run(["esphome", "compile", "host.yaml", "--only-generate"], cwd=tmp / "tests", check=True)
    src = next(tmp.rglob("crow-sim/src"))
    cxx = os.environ.get("CXX", "c++")
    skip = {"host/core.cpp", "host/gpio.cpp", "host/hal.cpp"}
    sources = [p for p in (src / "esphome").rglob("*.cpp") if not any(p.as_posix().endswith("/"+s) for s in skip)]
    sources.append(tests / "test.cpp")

    def build(item):
        i, source = item
        obj = tmp / f"{i}.o"
        subprocess.run([cxx, "-std=c++20", "-DUSE_HOST", "-I", src, "-c", source, "-o", obj], check=True)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        objects = list(pool.map(build, enumerate(sources)))
    subprocess.run([cxx, *objects, "-o", tmp / "test"], check=True)
    subprocess.run([tmp / "test"], env={**os.environ, "ESPHOME_PREFDIR": str(tmp / "prefs")}, check=True)
