#!/usr/bin/env python3
"""Prepare the pinned UAM compiler and an isolated ARM64 bridge for the game."""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import tarfile
import zipfile

HERE = Path(__file__).resolve().parent
REPO = next(p for p in HERE.parents if (p / ".git").exists())
BUILD = REPO / "build" / "uam-runtime"
DL = BUILD / "downloads"
BRIDGE = REPO / "src/runtime/uam_bridge.cpp"
EXPORTS = ("scrap_uam_compile", "scrap_uam_free", "scrap_uam_validate")
PROVEN_ARCHIVE_SHA = "2a1020a49a919c173b4a50fdc002d17491ba051ea14590bcfcee84fa0734569a"
REV = "5a5afc2bae8b55409ab36ba45be63fcb73f68993"
INPUTS = {
    "uam-5a5afc2.tar.gz": ("https://codeload.github.com/devkitPro/uam/tar.gz/" + REV,
        "179a9485689d7fa4e1e0e6adc5bc2de279572588e88b5394370458c026348a50"),
    "win_flex_bison-2.5.25.zip": (
        "https://github.com/lexxmark/winflexbison/releases/download/v2.5.25/win_flex_bison-2.5.25.zip",
        "8d324b62be33604b2c45ad1dd34ab93d722534448f55a16ca7292de32b6ac135"),
    "mako-1.3.10-py3-none-any.whl": ("Mako==1.3.10",
        "baef24a52fc4fc514a0887ac600f9f1cff3d82c61d4d700a1fa84d597b88db59"),
    "markupsafe-3.0.2-cp312-cp312-win_amd64.whl": ("MarkupSafe==3.0.2",
        "8e06879fc22a25ca47312fbe7c8264eb0b662f6db27cb2d3bbbc74b1df4b9b87"),
}
ARCH = ["-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]
COMMON = ["-O2", "-DNDEBUG", "-ffunction-sections", "-fdata-sections", "-D__SWITCH__",
          "-D_GNU_SOURCE", "-DDESKTOP", "-D_USE_MATH_DEFINES", "-ftls-model=local-exec"]
PATCH = HERE / "adapt.py"


def sha(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def output(args, cwd=None, env=None):
    return sp.check_output(list(map(str, args)), cwd=cwd, env=env, stderr=sp.STDOUT)


def run(args, cwd=None, env=None, log=None):
    args = list(map(str, args))
    if log is None:
        sp.run(args, cwd=cwd, env=env, check=True)
    else:
        with log.open("wb") as fd:
            fd.write((sp.list2cmdline(args) + "\n").encode())
            fd.flush()
            r = sp.run(args, cwd=cwd, env=env, stdout=fd, stderr=sp.STDOUT)
        if r.returncode:
            print(log.read_text(encoding="utf-8", errors="replace")[-4500:], flush=True)
            raise RuntimeError(f"exit {r.returncode}; see {log}")


def prepare(fetch):
    DL.mkdir(parents=True, exist_ok=True)
    wheels = DL / "requirements-uam.lock"
    wheels.write_text("".join(f"{url} --hash=sha256:{h}\n" for url, h in INPUTS.values()
                              if not url.startswith("https:")), encoding="ascii")
    for name, (origin, digest) in INPUTS.items():
        p = DL / name
        if not p.is_file() and fetch:
            if origin.startswith("https:"):
                tmp = p.with_suffix(p.suffix + ".part")
                run(["curl.exe", "--fail", "--location", "--silent", "--show-error",
                     "--output", tmp, origin])
                if sha(tmp) != digest:
                    raise RuntimeError(f"download SHA-256 mismatch: {tmp}")
                tmp.replace(p)
            else:
                run([sys.executable, "-m", "pip", "--disable-pip-version-check", "download",
                     "--only-binary=:all:", "--no-deps", "--no-cache-dir", "--require-hashes",
                     "--dest", DL, "-r", wheels])
        if not p.is_file() or sha(p) != digest:
            raise RuntimeError(f"missing or wrong SHA-256: {p}; fetch with --fetch")
    return wheels


def generate(src, gen, env, bison, flex, log):
    glsl = src / "mesa-imported" / "glsl"
    gen.mkdir(parents=True, exist_ok=True)
    (gen / "glcpp").mkdir(exist_ok=True)
    cases = (
        (gen, glsl, "glsl_parser.yy", "glsl_parser.cpp", "glsl_parser.h", "_mesa_glsl_",
         "glsl_lexer.ll", "glsl_lexer.cpp"),
        (gen / "glcpp", glsl / "glcpp", "glcpp-parse.y", "glcpp-parse.c", "glcpp-parse.h",
         "glcpp_parser_", "glcpp-lex.l", "glcpp-lex.c"),
    )
    for dest, inp, gram, parser, header, prefix, lex, lexer in cases:
        grammar = Path(os.path.relpath(inp / gram, dest)).as_posix()
        lexfile = Path(os.path.relpath(inp / lex, dest)).as_posix()
        run([bison, "-o", parser, "-p", prefix, f"--defines={header}", grammar],
            cwd=dest, env=env, log=log / f"{parser}.log")
        run([flex, "-o", lexer, lexfile], cwd=dest, env=env, log=log / f"{lexer}.log")
    for argument, suffix in (("enum", ""), ("constant", "_constant"), ("strings", "_strings")):
        (gen / f"ir_expression_operation{suffix}.h").write_bytes(
            output([sys.executable, glsl / "ir_expression_operation.py", argument], cwd=gen, env=env))


def units(root, gen):
    units = []
    locals_ = ("source", "mesa-imported/codegen", "mesa-imported/tgsi", "mesa-imported/util",
               "mesa-imported/cso_cache", "mesa-imported/glsl", "mesa-imported/glsl/glcpp",
               "mesa-imported/compiler", "mesa-imported/program", "mesa-imported/state_tracker",
               "mesa-imported/main")
    for path in locals_:
        build_file = root / path / "meson.build"
        block, = re.findall(r"uam_files \+= files\((.*?)\n\)", build_file.read_text(), re.S)
        units.extend(root / path / name for name in re.findall(r"'([^']+\.(?:cpp|c))'", block)
                     if (path, name) != ("source", "main.cpp"))
    if len(units) != 174 or len(set(units)) != 174 or not all(p.is_file() for p in units):
        raise RuntimeError("pinned Meson translation unit list changed")
    return units + [gen / p for p in ("glsl_parser.cpp", "glsl_lexer.cpp",
                                       "glcpp/glcpp-parse.c", "glcpp/glcpp-lex.c")]


def build(dkp, fetch=False, jobs=4, reuse_probe=None):
    tool = dkp / "devkitA64" / "bin"
    a64 = {n: tool / f"aarch64-none-elf-{n}.exe" for n in ("gcc", "g++", "ar", "nm", "ld", "objcopy")}
    libnx = dkp / "libnx"
    specs = libnx / "switch.specs"
    nx_tools = dkp / "tools" / "bin"
    dklib = libnx / "lib"
    dk = {
        str(path.relative_to(dkp)): sha(path)
        for path in (a64["gcc"], a64["g++"], a64["ar"], specs, libnx / "switch.ld",
                     libnx / "lib/libnx.a", dklib / "libdeko3dd.a", nx_tools / "elf2nro.exe",
                     nx_tools / "nacptool.exe",
                     libnx / "include/switch.h", libnx / "include/deko3d.h")
    }
    env = os.environ.copy()
    env["DEVKITPRO"] = dkp.as_posix()
    env["DEVKITA64"] = (dkp / "devkitA64").as_posix()
    env["SOURCE_DATE_EPOCH"] = "1740000000"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PYTHONUTF8"] = "1"


    out = BUILD
    log = out / "logs"
    log.mkdir(parents=True, exist_ok=True)
    lib = out / "libuam.a"
    src = out / ("upstream-" + sha(PATCH)[:12]) / f"uam-{REV}"
    if reuse_probe:
        # Windows development shortcut, not an external dependency. Accept
        # only the archive reproduced independently by both authorized PoCs.
        proof = json.loads((reuse_probe / "manifest.json").read_text(encoding="utf-8"))
        lib, src = reuse_probe / "libuam.a", reuse_probe / src.parent.name / src.name
        if (proof["upstream"] != REV or proof["adapt_sha256"] != sha(PATCH) or
                proof["sdk_sha256"] != dk or sha(lib) != PROVEN_ARCHIVE_SHA or
                not (src / "source/compiler_iface.h").is_file()):
            raise RuntimeError("The supplied local PoC archive/SDK is not the verified build")
        build_inputs = {"upstream": REV, "adapt_sha256": sha(PATCH),
                        "sdk_sha256": dk, "reused_verified_poc": True,
                        "recipe": sha(Path(__file__))}
    else:
        wheels = prepare(fetch)
        source = out / ("upstream-" + (sha(PATCH)[:12] if PATCH.is_file() else "unpatched"))
        src = source / f"uam-{REV}"
        tools = out / "winflexbison"
        pydeps = out / "pydeps"
        if not (source / "source.ok").is_file():
            source.mkdir(parents=True, exist_ok=True)
            with tarfile.open(DL / "uam-5a5afc2.tar.gz") as tar:
                tar.extractall(source, filter="data")
            if PATCH.is_file():
                run([sys.executable, PATCH, src], env=env, log=log / "adapt.log")
            (source / "source.ok").touch()
        if not (tools / "win_bison.exe").is_file():
            with zipfile.ZipFile(DL / "win_flex_bison-2.5.25.zip") as archive:
                archive.extractall(tools)
        if not (pydeps / "mako/__init__.py").is_file():
            run([sys.executable, "-m", "pip", "--disable-pip-version-check", "install",
                 "--no-index", "--no-deps", "--require-hashes", "--find-links", DL, "--target",
                 pydeps, "-r", wheels], env=env, log=log / "pydeps.log")
        env["PYTHONPATH"] = str(pydeps)
        bison, flex = (tools / f"win_{n}.exe" for n in ("bison", "flex"))
        gen = source / "gen" / "glsl"
        if not (source / "gen.ok").exists():
            generate(src, gen, env, bison, flex, log)
            (source / "gen.ok").touch()

        flags = ARCH + COMMON
        libpaths = [src / "mesa-imported", src / "source", gen.parent, gen, gen / "glcpp",
                    libnx / "include"]
        libs = [f"-I{p.as_posix()}" for p in libpaths]
        prefix = [f"-ffile-prefix-map={src.as_posix()}=/uam",
                  f"-ffile-prefix-map={gen.as_posix()}=/uam-gen",
                  f"-ffile-prefix-map={HERE.as_posix()}=/uam-poc"]
        srcunits = units(src, gen)
        objdir = out / "objects"
        objdir.mkdir(exist_ok=True)
        gfiles = {p.relative_to(gen).as_posix(): sha(p) for p in sorted(gen.rglob("*")) if p.is_file()}
        versions = {
            "compiler": output([a64["gcc"], "--version"], env=env).decode().splitlines()[0],
            "bison": output([bison, "--version"], env=env).decode().splitlines()[0],
            "flex": output([flex, "--version"], env=env).decode().splitlines()[0],
            "python": sys.version.split()[0],
        }
        build_inputs = {"upstream": REV, "adapt_sha256": sha(PATCH) if PATCH.is_file() else None,
                        "tools": versions, "inputs": {n: h for n, (_, h) in INPUTS.items()},
                        "sdk_sha256": dk, "common_flags": flags, "generated_sha256": gfiles,
                        "recipe": sha(Path(__file__))}
        fingerprint = hashlib.sha256(json.dumps(build_inputs, sort_keys=True).encode()).hexdigest()
        lib = out / "libuam.a"
        libstamp = out / "lib.stamp"
        prev = libstamp.read_text() if libstamp.is_file() else ""
        if prev != fingerprint:
            libstamp.unlink(missing_ok=True)
            obj_cache = objdir / fingerprint[:20]
        else:
            obj_cache = objdir / prev[:20]
        obj_cache.mkdir(exist_ok=True)
        upstream_objs = [obj_cache / f"{i:03d}-{p.stem}.o" for i, p in enumerate(srcunits)]
        def compile_unit(source, obj, app=False):
            cpp = source.suffix == ".cpp"
            cc = a64["g++" if cpp else "gcc"]
            std = ["-std=gnu++11"] if cpp else ["-std=gnu99", "-Werror=implicit-function-declaration"]
            tmp = obj.with_suffix(".tmp.o")
            run([cc, *flags, *std, *libs, *prefix,
                 f"-I{HERE.as_posix()}", "-c", source.as_posix(), "-o", tmp.as_posix()],
                env=env, log=log / f"{obj.stem}.log")
            tmp.replace(obj)
        pending = [(s, o) for s, o in zip(srcunits, upstream_objs) if not o.is_file()]
        print(f"UAM: {len(upstream_objs)} ARM64 objects, {len(pending)} to build; jobs={jobs}", flush=True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as tp:
            batch = iter(pending)
            submitted = {tp.submit(compile_unit, *x) for _, x in zip(range(jobs), batch)}
            done_count = 0
            while submitted:
                done, submitted = concurrent.futures.wait(submitted, return_when=concurrent.futures.FIRST_COMPLETED)
                for future in done:
                    future.result()
                    done_count += 1
                    item = next(batch, None)
                    if item is not None:
                        submitted.add(tp.submit(compile_unit, *item))
                if done_count and (done_count % 20 == 0 or not submitted):
                    print(f"compiled {done_count}/{len(pending)}", flush=True)
        if prev != fingerprint or pending or not lib.is_file():
            tmp = out / "libuam.tmp.a"
            tmp.unlink(missing_ok=True)
            run([a64["ar"], "rcsD", tmp, *upstream_objs], env=env, log=log / "ar.log")
            tmp.replace(lib)
            libstamp.write_text(fingerprint, encoding="ascii")
        print(f"libuam.a {sha(lib)} {lib.stat().st_size} bytes", flush=True)

    compiler_source = src / "source"
    bridge = out / "uam_bridge.o"
    combined = out / "uam-reloc.o"
    final = out / "uam-runtime.o"
    temp = out / "uam-runtime.tmp.o"
    audit = {**build_inputs, "archive_sha256": sha(lib),
             "bridge_sha256": sha(BRIDGE), "bridge_header_sha256": sha(BRIDGE.with_suffix(".h")),
             "isolation_tools_sha256": {name: sha(a64[name]) for name in ("ld", "objcopy", "nm")}}
    receipt = out / "manifest.json"
    if receipt.exists() and final.exists():
        previous = json.loads(receipt.read_text(encoding="utf-8"))
        if previous == {**audit, "output_sha256": sha(final), "exports": list(EXPORTS)}:
            return final

    run([a64["g++"], *ARCH, *COMMON, "-std=gnu++11",
         f"-I{compiler_source.as_posix()}", f"-I{(src / 'mesa-imported').as_posix()}",
         f"-I{(libnx / 'include').as_posix()}",
         f"-ffile-prefix-map={REPO.as_posix()}=/scrapcomp",
         "-c", BRIDGE, "-o", bridge], env=env, log=log / "bridge.log")
    # Resolve all UAM-to-UAM references, including weak Mesa C++ definitions,
    # before hiding every symbol except the three C ABI functions. Allocate
    # COMDAT groups now so the final linker cannot select a Mesa/SDL group
    # instead of ours. Runtime imports (libc/C++ ABI) remain unresolved here.
    run([a64["ld"], "-r", "--force-group-allocation", "--whole-archive", lib,
         "--no-whole-archive", bridge, "-o", combined], env=env, log=log / "reloc.log")
    run([a64["objcopy"], *(arg for symbol in EXPORTS for arg in ("-G", symbol)),
         combined, temp], env=env, log=log / "localize.log")
    symbols = output([a64["nm"], "--defined-only", "-g", temp], env=env).decode()
    externals = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    if externals != set(EXPORTS):
        raise RuntimeError(f"Unexpected global UAM symbols: {sorted(externals)}")
    imports = output([a64["nm"], "-u", temp], env=env).decode()
    (out / "symbols.txt").write_text(symbols + "\n" + imports, encoding="utf-8")
    temp.replace(final)
    audit.update(output_sha256=sha(final), exports=list(EXPORTS))
    receipt.write_text(json.dumps(audit, indent=2) + "\n", encoding="utf-8")
    return final


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--devkitpro", type=Path, default=Path("C:/devkitPro"))
    parser.add_argument("--fetch", action="store_true", help="allow downloads of lock-verified inputs")
    parser.add_argument("--reuse-verified-probe", type=Path, help="local PoC containing the proven archive")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    result = build(args.devkitpro.resolve(), args.fetch, args.jobs, args.reuse_verified_probe)
    print(f"{result}\n{sha(result)}", flush=True)
