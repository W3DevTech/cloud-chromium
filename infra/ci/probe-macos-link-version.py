import hashlib
import os
from pathlib import Path
import platform
import runpy
import shutil
import subprocess

source = Path.cwd().resolve()
assert platform.system() == "Darwin" and platform.machine() == "arm64"
helper = runpy.run_path(os.environ["GITHUB_WORKSPACE"] + "/infra/ci/chromium-build-checkpoint.py")
driver = source / helper["APPLE_LINKER"]
old_source = subprocess.check_output(["git", "show", "HEAD:" + str(helper["APPLE_LINKER"])])
assert driver.read_bytes() == old_source
digest = hashlib.sha256(old_source).hexdigest()
original_time = driver.stat().st_mtime_ns
out = source / "out/CloudChrome"
out.mkdir(parents=True, exist_ok=True)
(out / "args.gn").write_text('is_debug=false\nis_component_build=false\nsymbol_level=0\nblink_symbol_level=0\nv8_symbol_level=0\nuse_clang_modules=false\ncc_wrapper="sccache"\n')
baseline = Path(os.environ["RUNNER_TEMP"]) / "baseline-gn"
baseline.mkdir()
def generate():
    subprocess.run(["gn", "gen", str(out)], check=True)
    return hashlib.sha256((out/"toolchain.ninja").read_bytes()).hexdigest()
try:
    os.utime(driver, (1796200844, 1796200844))
    first = generate()
    shutil.copyfile(out / "toolchain.ninja", baseline / "toolchain.ninja")
    os.utime(driver, (1796221599, 1796221599))
    fresh = generate()
    assert fresh != first
    helper["restore_apple_linker_version"](source, baseline, digest)
    assert int(driver.stat().st_mtime) == 1796200844
    restored = generate()
    assert restored == first
    driver.write_bytes(old_source + b"\n")
    os.utime(driver, (1796221599, 1796221599))
    helper["restore_apple_linker_version"](source, baseline, digest)
    assert int(driver.stat().st_mtime) == 1796221599
    changed = generate()
    assert changed == fresh
    print(f"PASS arm64 GN graph SHA-256 baseline={first} fresh={fresh} restored={restored} changed={changed}")
finally:
    driver.write_bytes(old_source)
    os.utime(driver, ns=(original_time, original_time))
