#!/usr/bin/env python3
"""Prove the UAM namespace boundary against the SDK used by the game link."""
import argparse
import json
from pathlib import Path
import re
import subprocess as sp

from build import EXPORTS, REPO, sha


def tool(command):
    return sp.check_output(command, text=True, encoding="utf-8", errors="replace")


def symbols(nm, archive, mode):
    out = tool([nm, "-g", mode, archive])
    return set(re.findall(r"(?m)^\s*(?:[0-9a-fA-F]+\s+)?[A-Za-z] (\S+)$", out))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--devkitpro", type=Path, default=Path("C:/devkitPro"))
    parser.add_argument("--verified-archive", type=Path, help="override raw libuam.a path for audited PoC reuse")
    parser.add_argument("--game-build", default="switch-game-uam",
                        help="existing experimental build directory under build/")
    args = parser.parse_args()
    if not re.fullmatch(r"switch-game-uam(?:-[a-z0-9][a-z0-9-]*)?", args.game_build):
        parser.error("Invalid experimental game build directory")
    base = REPO / "build" / args.game_build
    actual = json.loads((base/"manifest.json").read_text(encoding="utf-8"))
    output = base / "scrapcomp_switch.elf"
    map_ = base / "scrapcomp_switch.map"
    for filename, digest in actual["outputs"].items():
        if sha(base/filename) != digest:
            raise RuntimeError(f"Game artifact changed: {filename}")
    if not actual["settings"]["runtime_uam"]:
        raise RuntimeError("Not a UAM game link")
    private = REPO/"build/uam-runtime/uam-runtime.o"
    raw = args.verified_archive or REPO/"build/uam-runtime/libuam.a"
    receipt = actual["uam_runtime"]
    if sha(private) != receipt["output_sha256"] or sha(raw) != receipt["archive_sha256"]:
        raise RuntimeError("Compiler input identities differ")

    dk = args.devkitpro.resolve()
    prefix = dk/"devkitA64/bin"
    nm = prefix/"aarch64-none-elf-nm.exe"
    externals = symbols(nm, private, "--defined-only")
    imports = symbols(nm, private, "-u")
    raw_syms = symbols(nm, raw, "--defined-only")
    sdk = dk/"portlibs/switch/lib"
    names = ("libEGL.a", "libglapi.a", "libdrm_nouveau.a", "libSDL2.a")
    overlap = {}
    for name in names:
        other = symbols(nm, sdk/name, "--defined-only")
        overlap[name] = sorted(raw_syms & other)
        if externals & other or imports & other:
            raise RuntimeError(f"UAM external symbol is resolved in {name}")
    if externals != set(EXPORTS) or not any(overlap.values()):
        raise RuntimeError("Unexpected UAM namespace audit")
    linked = symbols(nm, output, "--defined-only")
    disk_build = actual.get("uam_cache_build")
    expected_resolver = ({"deko_uam_resolve", "deko_uam_disk_read", "deko_uam_disk_write"} if disk_build
                         else {"deko_uam_compile"})
    if not (externals | expected_resolver).issubset(linked) or "scrap_uam_test_fail_payload_write" in linked:
        raise RuntimeError("Unexpected UAM game resolver or fault-injection code")
    elf_audit = tool([prefix/"aarch64-none-elf-readelf.exe", "-h", "-d", output])
    if "AArch64" not in elf_audit or "(NEEDED)" in elf_audit:
        raise RuntimeError("Unexpected ELF architecture or dynamic library")
    data = map_.read_text(encoding="utf-8", errors="replace")
    if "uam-runtime.o" not in data or "--allow-multiple-definition" in data:
        raise RuntimeError("Unexpected game link map")
    result = {"outputs": actual["outputs"], "uam_runtime_sha256": sha(private),
              "uam_exports": sorted(externals), "uam_import_count": len(imports),
              "unisolated_sdk_overlap": overlap,
              "sdk_archives_sha256": {name: sha(sdk/name) for name in names},
              "elf": "AArch64, no DT_NEEDED", "uam_cache_build": disk_build}
    audit_dir = base if disk_build else REPO/"build/uam-game-integration"
    (audit_dir/"link-audit.json").write_text(json.dumps(result, indent=2)+"\n", encoding="utf-8")
    (audit_dir/"game-elf-audit.txt").write_text(elf_audit, encoding="utf-8")
    print(json.dumps({**result, "unisolated_sdk_overlap": {k: len(v) for k,v in overlap.items()}},
                     indent=2), flush=True)


if __name__ == "__main__":
    main()
