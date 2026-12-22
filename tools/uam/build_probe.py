#!/usr/bin/env python3
"""Build a test NRO using the same cache/arena installation code as the game."""
import argparse
import json
import os
from pathlib import Path

from build import ARCH, REPO, output, run, sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--devkitpro", type=Path, default=Path("C:/devkitPro"))
    args = parser.parse_args()
    dkp = args.devkitpro.resolve()
    out = REPO / "build/uam-game-integration/disk-resolver-probe"
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, DEVKITPRO=dkp.as_posix(), DEVKITA64=(dkp / "devkitA64").as_posix())
    tool = dkp / "devkitA64/bin"
    sdk = dkp / "tools/bin"
    nx = dkp / "libnx"
    obj = REPO / "build/uam-runtime/uam-runtime.o"
    manifest = json.loads(obj.with_name("manifest.json").read_text(encoding="utf-8"))
    if sha(obj) != manifest["output_sha256"]:
        raise RuntimeError("The UAM object must match the verified build manifest")
    identity = out / "scrap_uam_cache_identity.h"
    identity_rule = REPO / "cmake/UamCacheIdentity.cmake"
    msys = dkp / "msys2/usr/bin"

    def posix(path):
        return output([msys / "cygpath.exe", "-u", path], env=env).decode().strip()

    run([msys / "cmake.exe", f"-DSCRAP_UAM_HEADER={posix(identity)}",
         f"-DSCRAP_REPO={posix(REPO)}", f"-DSCRAP_DKP={posix(dkp)}",
         f"-DSCRAP_UAM_OBJECT={posix(obj)}", "-P", posix(identity_rule)],
        env=env, log=out/"identity.log")
    xr = REPO / "runtime/xboxrecomp/src/nv2a_gl"
    scr = REPO / "src"
    srcs = [REPO / "tests/deko_uam_resolver_probe.c",
            scr / "platform/switch/nv2a_deko_uam.c",
            scr / "platform/switch/nv2a_deko_uam_disk.c",
            scr / "runtime/nv2a_deko_shader.c", scr / "runtime/nv2a_deko_glsl.c",
            xr / "gl_vsh.c", xr / "gl_psh.c"]
    objs = []
    for src in srcs:
        part = out / (src.stem + ".o")
        run([tool / "aarch64-none-elf-gcc.exe", *ARCH, "-std=gnu11", "-O2",
             "-D__SWITCH__", "-DSCRAP_UAM_DISK_FAULT_TEST", "-I" + out.as_posix(), "-ffunction-sections", "-fdata-sections", "-Wall",
             "-Werror=implicit-function-declaration", "-I" + xr.as_posix(),
             "-I" + (nx/"include").as_posix(), "-c", src, "-o", part], env=env,
            log=out / (src.stem + ".log"))
        objs.append(part)

    elf, map_, nro, nacp = (out / f"deko_uam_resolver.{s}" for s in ("elf", "map", "nro", "nacp"))
    run([tool / "aarch64-none-elf-g++.exe", *ARCH, f"-specs={(nx/'switch.specs').as_posix()}",
         f"-Wl,-Map,{map_.as_posix()},--gc-sections", "-o", elf, *objs, obj,
         f"-L{(nx/'lib').as_posix()}", "-ldeko3dd", "-lnx", "-lm"], env=env, log=out/"link.log")
    run([sdk / "nacptool.exe", "--create", "Scrapcomp UAM resolver probe", "Scrapcomp NX", "1.0", nacp],
        env=env, log=out/"nacptool.log")
    run([sdk / "elf2nro.exe", elf, nro, f"--nacp={nacp.as_posix()}"], env=env, log=out/"elf2nro.log")
    products = (elf, map_, nro, nacp)
    (out / "manifest.json").write_text(json.dumps({
        "uam_object_sha256": sha(obj),
        "uam_cache_build": identity.read_text(encoding="ascii").split('"')[1],
        "sources": {p.relative_to(REPO).as_posix(): sha(p) for p in srcs},
        "artifacts": {p.name: {"bytes": p.stat().st_size, "sha256": sha(p)} for p in products},
    }, indent=2) + "\n", encoding="utf-8")
    print(f"{nro}\n{sha(nro)}", flush=True)


if __name__ == "__main__":
    main()
