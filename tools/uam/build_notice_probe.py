#!/usr/bin/env python3
"""Build a game-free visual control for the optional hardware compile notice."""
import argparse
import json
import os
from pathlib import Path

from build import ARCH, REPO, run, sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--devkitpro", type=Path, default=Path("C:/devkitPro"))
    args = parser.parse_args()
    dkp = args.devkitpro.resolve()
    env = dict(os.environ, DEVKITPRO=dkp.as_posix(), DEVKITA64=(dkp / "devkitA64").as_posix())
    out = REPO / "build/uam-notice-probe-en"
    out.mkdir(parents=True, exist_ok=True)
    obj = REPO / "build/uam-runtime/uam-runtime.o"
    manifest = json.loads(obj.with_name("manifest.json").read_text(encoding="utf-8"))
    if sha(obj) != manifest["output_sha256"]:
        raise RuntimeError("The UAM object must match the verified build manifest")
    nx, tool, sdk = dkp / "libnx", dkp / "devkitA64/bin", dkp / "tools/bin"
    sources = (REPO / "tests/deko_uam_notice_probe.c",
               REPO / "src/platform/switch/uam_compile_notice.c")
    objects = []
    for src in sources:
        part = out / (src.stem + ".o")
        run([tool / "aarch64-none-elf-gcc.exe", *ARCH, "-D__SWITCH__", "-O2",
             "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I" + (nx/"include").as_posix(),
             "-c", src, "-o", part], env=env, log=out / (src.stem + ".log"))
        objects.append(part)
    elf, map_, nro, nacp = (out / f"notice_probe.{s}" for s in ("elf", "map", "nro", "nacp"))
    run([tool / "aarch64-none-elf-g++.exe", *ARCH, f"-specs={(nx/'switch.specs').as_posix()}",
         f"-Wl,-Map,{map_.as_posix()},--gc-sections", "-o", elf, *objects, obj,
         f"-L{(nx/'lib').as_posix()}", "-lnx", "-lm"], env=env, log=out / "link.log")
    run([sdk / "nacptool.exe", "--create", "Scrapcomp shader notice probe", "Scrapcomp NX", "1.0", nacp],
        env=env, log=out / "nacptool.log")
    run([sdk / "elf2nro.exe", elf, nro, f"--nacp={nacp.as_posix()}"], env=env, log=out / "elf2nro.log")
    (out / "manifest.json").write_text(json.dumps({
        "uam_object_sha256": sha(obj),
        "sources": {p.relative_to(REPO).as_posix(): sha(p) for p in sources},
        "artifacts": {p.name: {"bytes": p.stat().st_size, "sha256": sha(p)}
                      for p in (elf, map_, nro, nacp)},
    }, indent=2) + "\n", encoding="utf-8")
    print(f"{nro}\n{sha(nro)}", flush=True)


if __name__ == "__main__":
    main()
