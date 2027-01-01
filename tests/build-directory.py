# SPDX-License-Identifier: MIT
"""Fresh-source BUILD_DIR regression: no ignored default generated headers."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

source = Path(__file__).resolve().parent.parent
env = dict(os.environ, LC_ALL="C")
# This independent bounded build has no access to the parent's jobserver FDs.
# Pass explicit SDK/toolchain values, not inherited parallel submake options.
for variable in ("MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES"):
    env.pop(variable, None)
with tempfile.TemporaryDirectory(prefix="continuity-build-directory-") as name:
    root = Path(name)
    project = root / "source"
    project.mkdir()
    for directory in ("include", "src", "protocols", "tests"):
        shutil.copytree(source / directory, project / directory)
    shutil.copyfile(source / "Makefile", project / "Makefile")
    build = root / "output"
    command = ["make", "-rR", "-j2", "BUILD_DIR=" + str(build), "all", "mdns-test"]
    # Environment carries caller-selected installed/staged SDK and toolchain.
    for variable in ("CORE_ROOT", "MDNS_ROOT", "CC", "BASE_CFLAGS", "BASE_ASFLAGS", "BASE_LDFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "LDLIBS"):
        if variable in env:
            command.append(variable + "=" + env[variable])
    assert not (project / "build").exists()
    subprocess.run(command, cwd=project, env=env, check=True, timeout=120)
    assert (build / "gen/ext-data-control-v1-protocol.h").is_file()
    assert not (project / "build").exists(), "default build directory must not be consulted/created"
    # Force a recompilation with poisonous stale default headers present.
    poison = project / "build/gen"
    poison.mkdir(parents=True)
    for header in ("ext-data-control-v1-protocol.h", "wlr-data-control-unstable-v1-protocol.h"):
        (poison / header).write_text('#error "stale default generated header was consumed"\n')
    (build / "clipboard.o").unlink()
    subprocess.run(command, cwd=project, env=env, check=True, timeout=120)
print("BUILD_DIR: fresh source and poisoned default headers, owned strict recipe: PASS")
