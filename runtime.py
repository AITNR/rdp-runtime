#!/usr/bin/env python3
"""Windows x64 shared RDP runtime prototype (pack/audit/stage, no network)."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import struct
import subprocess
import sys
import tempfile
import zipfile

VERSION = "0.1.0-rc.2"
BRIDGE_ABI = 1
ABI_LOCK = Path(__file__).with_name("abi-lock.json")
YOMORI = "f25b29810bbb0a1f63aba0550e485e8d408ffe1e"
MAS = "7f295226ea8e102cd4bcc924c432116aa7b9c0a0"
VCPKG = "10541e317a660f4165ba4ac2851ab54a8d4577b1"
FREERDP = "d27a4f7c1c63b62a5e60e5d939ad116cfb58ffc1"
PDIR = "winui3/native-deps/patches"
NATIVE = "winui3/src/Yomori.RdpNative"
COMMENTS = r"/\*[\s\S]*?\*/|//[^\r\n]*"
DLLS = set(("ycn_rdp freerdp3 freerdp-client3 winpr3 cjson libcrypto-3-x64 libssl-3-x64 "
            "legacy z avcodec-63 avutil-61 swscale-10 swresample-7").split())
DLLS = {x + ".dll" for x in DLLS}
ABI_Y = {"ycn_rdp_avc444_present_sample_v1", "ycn_rdp_decode_api_version"}
ABI_M = {"ycn_rdp_" + x for x in
         ("connect_ex2 disconnect diag copy_frame avc444_active_v1 avc444_present_v1 "
          "avc444_disable_v1 avc444_release_v1 send_key send_mouse send_keyboard_sync "
          "decode_capabilities").split()}
NATIVE_FILES = DLLS | {"ycn_rdp.pdb", "ycn_rdp.capabilities.json"}
LICENSES = {"freerdp.txt", "ffmpeg.txt", "cjson.txt", "openssl.txt", "zlib.txt", "sources.json"}
FILES = ({"runtime/" + x for x in NATIVE_FILES}
         | {"licenses/" + x for x in LICENSES | {"Yomori-GPL-3.0.txt"}}
         | {"sdk/include/ycn_rdp.h", "sdk/include/cjson/cJSON.h", "sdk/lib/ycn_rdp.lib",
            "sdk/lib/cjson.lib", "native-deps.lock.json", "runtime-pe-verification.json",
            "build-origin.json", "abi-lock.json"})
LIMIT = 192 * 1024 * 1024


def need(ok, msg):
    if not ok:
        raise ValueError(msg)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def jd(data):
    return json.loads(data.decode("utf-8-sig"))


def jb(data):
    return (json.dumps(data, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode()


def read(p):
    need(p.is_file() and not p.is_symlink(), f"not a regular file: {p}")
    return p.read_bytes()


def lock_data():
    raw = read(ABI_LOCK)
    lock = jd(raw)
    need(lock.get("bridge_decode_abi") == BRIDGE_ABI and lock.get("schema") == 1
         and lock.get("arch") == "win-x64", "incompatible local ABI lock")
    exports = lock.get("exports", [])
    need(len(exports) == len(set(exports)) and ABI_Y | ABI_M <= set(exports),
         "invalid local ABI-lock export inventory")
    return raw, set(exports)


def git(path, *cmd):
    return subprocess.check_output(["git", "-C", path, *cmd], text=True).strip()


def git_clean(path, head, paths):
    need(git(path, "rev-parse", "HEAD") == head, "unexpected source SHA")
    need(not git(path, "status", "--porcelain", "--", *paths), "source has local changes")


def pe_exports(data):
    def u16(off):
        return struct.unpack_from("<H", data, off)[0]

    def u32(off):
        return struct.unpack_from("<I", data, off)[0]

    need(data[:2] == b"MZ", "not a PE")
    p = u32(0x3C)
    need(data[p:p+4] == b"PE\0\0" and u16(p+4) == 0x8664, "not an AMD64 PE")
    opt = p + 24
    need(u16(opt) == 0x20B, "not a PE32+")
    sections = []
    for i in range(u16(p+6)):
        vsize, vaddr, size, raw = struct.unpack_from("<4I", data, opt + u16(p+20) + 40*i + 8)
        sections.append((vaddr, min(vsize or size, size), raw))

    def position(rva, n=1):
        for address, length, raw in sections:
            if address <= rva and rva + n <= address + length:
                off = raw + rva - address
                need(off + n <= len(data), "PE section outside file")
                return off
        raise ValueError("PE RVA outside backed sections")

    base = u32(opt + 112)
    if not base:
        return set()
    p = position(base, 40)
    count = u32(p + 24)
    need(count <= 65536, "invalid PE name count")
    if not count:
        return set()
    np = position(u32(p + 32), count*4)
    out = set()
    for i in range(count):
        off = position(u32(np+i*4))
        end = data.find(b"\0", off, min(len(data), off+4096))
        need(end > off, "unterminated export")
        out.add(data[off:end].decode("ascii"))
    return out


def imports(data, target):
    need(data[:8] == b"!<arch>\n", "bad import archive")
    p, names = 8, set()
    while p < len(data):
        need(p+60 <= len(data) and data[p+58:p+60] == b"\x60\n", "bad archive member")
        n = int(data[p+48:p+58].decode("ascii").strip())
        end = p + 60 + n
        need(n >= 0 and end <= len(data), "truncated import archive")
        item = data[p+60:end]
        if len(item) >= 20 and item[:4] == b"\0\0\xff\xff":
            ver, machine, _, size = struct.unpack_from("<HHII", item, 4)
            if ver == 0:
                need(machine == 0x8664 and size <= len(item)-20, "non-AMD64 or invalid import")
                parts = item[20:20+size].split(b"\0")
                if len(parts) >= 3 and parts[1].decode("ascii").lower() == target:
                    names.add(parts[0].decode("ascii"))
        p = end + (n & 1)
    need(p == len(data) and names, f"no expected COFF imports for {target}")
    return names


def functions(text):
    return {name: re.sub(r"\s+", "", f"{ret}({args})")
            for ret, name, args in re.findall(
                r"\bYCN_API\s+(?!__)([\w\s\*]{1,70}?)\b(ycn_rdp_\w+)\s*\(([^;]*)\)\s*;",
                re.sub(COMMENTS, "", text))}


def compare_mas(mas, header):
    git_clean(mas, MAS, ["native/local-rdp"])
    used = set(re.findall(r"\b(ycn_rdp_\w+)\s*\(", re.sub(
        COMMENTS, "", read(mas / "native/local-rdp/host.cpp").decode())))
    need(used == ABI_M, f"MAS call graph changed: {sorted(used ^ ABI_M)}")
    old = read(mas / "native/local-rdp/yomori/RdpNative/ycn_rdp.h").decode()
    signatures_old, signatures_new = functions(old), functions(header)
    for n in sorted(used):
        need(n in signatures_old and signatures_old[n] == signatures_new.get(n),
             f"MAS export signature changed: {n}")
    for struct_name in ("ycn_rdp_params", "ycn_rdp_callbacks"):
        def fields(text):
            match = re.search(r"typedef\s+struct\s+" + struct_name + r"\s*\{(.*?)\}",
                              re.sub(COMMENTS, "", text), re.S)
            need(match, f"missing struct: {struct_name}")
            return re.sub(r"\s+", "", match.group(1))
        need(fields(old) == fields(header), f"MAS ABI field declaration changed: {struct_name}")
    return sorted(used)


def caps_ok(cap):
    need((cap["vcpkg_commit"], cap["triplet"], cap["freerdp_version"], cap["ffmpeg_version"])
         == (VCPKG, "x64-windows", "3.32.0", "9.0.2"), "unexpected capabilities baseline")


def audit(yomori, native, mas=None, clean=False, windows_checkout_eol=False):
    git_clean(yomori, YOMORI, [NATIVE, "winui3/native-deps", "winui3/third_party/licenses",
                             "winui3/tools/build_native.ps1", "winui3/tools/verify_native_runtime.py",
                             "winui3/tests", "LICENSE"])
    cp = native / "ycn_rdp.capabilities.json"
    caps_ok(jd(read(cp)))
    listed = {f.name for f in native.glob("*.dll")}
    need(listed == DLLS, f"unexpected native DLL inventory: {sorted(listed ^ DLLS)}")
    for x in DLLS:
        pe_exports(read(native / x))
    header = read(yomori / NATIVE / "ycn_rdp.h").decode()
    exports = pe_exports(read(native / "ycn_rdp.dll"))
    declared = set(functions(header))
    _, locked = lock_data()
    need(declared == locked, f"header ABI differs from lock: {sorted(declared ^ locked)}")
    need(exports == locked, f"DLL ABI differs from lock: {sorted(exports ^ locked)}")
    mas_calls = compare_mas(mas, header) if mas else []
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "pe.json"
        patch_folder = yomori / PDIR
        if windows_checkout_eol:
            # Recreate the exact text checkout of the already recorded Windows runner.
            # The upstream verifier still compares every SHA; no hashes are bypassed.
            patch_folder = Path(tmp) / "windows-patches"
            patch_folder.mkdir()
            for original in sorted((yomori / PDIR).glob("*.patch")):
                cooked = read(original).replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
                (patch_folder / original.name).write_bytes(cooked)
        args = [sys.executable, "-B", str(yomori / "winui3/tools/verify_native_runtime.py"),
                "--dir", str(native), "--require-ffmpeg", "--expect-hwaccel",
                "--forbid-system-gpu", "--allow-vc-runtime-external",
                "--capabilities", str(cp), "--lock", str(yomori / "winui3/native-deps/native-deps.lock.json"),
                "--patches-dir", str(patch_folder), "--json-out", str(report)]
        if clean:
            need(os.name == "nt", "--clean-load requires Windows")
            args += ["--clean-load", "--expect-ycn-h264-api"]
        subprocess.run(args, check=True)
        pe = jd(read(report))
    # Summarize the upstream verifier without embedding any build or user paths.
    return {"amd64_dll_count": len(DLLS), "export_count": len(exports), "declared_exports": len(declared),
            "mas_symbol_calls_checked": mas_calls, "mas_types_checked": ["ycn_rdp_params",
            "ycn_rdp_callbacks"] if mas else [], "clean_load_performed": clean,
            "windows_checkout_eol_recreated": windows_checkout_eol, "upstream_pe_verifier_exit": 0, "upstream_report_keys": sorted(pe)}


def check_sdk(files):
    for x in DLLS:
        pe_exports(files["runtime/" + x])
    lock, exports = lock_data()
    need(files["abi-lock.json"] == lock, "bundle ABI lock differs from the consumer lock")
    need(exports == pe_exports(files["runtime/ycn_rdp.dll"]), "bridge exports differ from ABI lock")
    need(exports <= imports(files["sdk/lib/ycn_rdp.lib"], "ycn_rdp.dll"), "missing bridge SDK import")
    need("cJSON_Parse" in imports(files["sdk/lib/cjson.lib"], "cjson.dll"), "missing cJSON SDK import")
    caps_ok(jd(files["runtime/ycn_rdp.capabilities.json"]))


def read_zip(bundle, expected):
    need(re.fullmatch(r"[a-f0-9]{64}", expected), "provide trusted lowercase SHA256")
    need(bundle.is_file() and not bundle.is_symlink() and bundle.stat().st_size <= LIMIT,
         "invalid input ZIP or file exceeds limit")
    with bundle.open("rb") as stream:
        need(hashlib.file_digest(stream, "sha256").hexdigest() == expected, "ZIP SHA256 mismatch")
        stream.seek(0)
        with zipfile.ZipFile(stream) as src:
            items = src.infolist()
            names = [x.filename for x in items]
            need(len(names) == len(set(x.casefold() for x in names))
                 and set(names) == FILES | {"manifest.json"}, "unexpected or duplicate ZIP entry")
            need(all(not x.is_dir() and not x.flag_bits & 1 and x.file_size > 0
                     and (x.external_attr >> 28) != 0xA for x in items)
                 and sum(x.file_size for x in items) <= LIMIT, "unsafe ZIP entry size or type")
            m = jd(src.read("manifest.json"))
            need(all(m.get(k) == v for k, v in identity().items()), "unexpected source/version/architecture")
            need(set(m["files"]) == FILES, "invalid manifest inventory")
            files = {}
            for name, item in m["files"].items():
                data = src.read(name)
                need(item == {"bytes": len(data), "sha256": sha(data)}, f"file hash mismatch: {name}")
                files[name] = data
    check_sdk(files)
    return files


def identity():
    return {"schema": 2, "version": VERSION, "bridge_decode_abi": BRIDGE_ABI,
            "arch": "win-x64", "yomori": YOMORI, "freerdp_commit": FREERDP,
            "vcpkg": VCPKG, "freerdp": "3.32.0", "ffmpeg": "9.0.2"}


def compose_zip(files, target):
    need(set(files) == FILES, "bad output inventory")
    manifest = {**identity(), "files": {k: {"bytes": len(v), "sha256": sha(v)}
                                       for k, v in sorted(files.items())}}
    with zipfile.ZipFile(target, "x", zipfile.ZIP_DEFLATED, compresslevel=7) as dest:
        dest.writestr("manifest.json", jb(manifest))
        for name, data in sorted(files.items()):
            dest.writestr(name, data)


def pack(a):
    need(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true",
         "producer runs only in Windows GitHub Actions")
    need(not a.out.exists() and not a.out.with_suffix(".zip.sha256").exists()
         and a.out.suffix == ".zip", "output ZIP or SHA file already exists")
    report = audit(a.yomori, a.native, a.mas, clean=True)
    origins = {"ci_repository": os.environ["GITHUB_REPOSITORY"], "ci_run_id": os.environ["GITHUB_RUN_ID"],
               "ci_attempt": os.environ["GITHUB_RUN_ATTEMPT"], "packager": os.environ["GITHUB_SHA"],
               "yomori": f"https://github.com/AITNR/Yomori/tree/{YOMORI}",
               "mas_audit_only": f"https://github.com/AITNR/AUTO-MAS/tree/{MAS}",
               "freerdp": f"https://github.com/FreeRDP/FreeRDP/tree/{FREERDP}",
               "ffmpeg": "https://github.com/FFmpeg/FFmpeg/tree/n9.0.2",
               "vcpkg": f"https://github.com/microsoft/vcpkg/tree/{VCPKG}",
               "status": "CI experiment; not a public release"}
    origins["recipe_hashes"] = [{"path": f.relative_to(a.yomori).as_posix(), "sha256": sha(read(f))}
                               for d in (a.yomori / PDIR, a.yomori / "winui3/native-deps/ports/freerdp")
                               for f in sorted(d.iterdir()) if f.is_file()]
    files = {"runtime/" + n: read(a.native / n) for n in NATIVE_FILES}
    files.update({"licenses/" + n: read(a.yomori / "winui3/third_party/licenses" / n) for n in LICENSES})
    files.update({"licenses/Yomori-GPL-3.0.txt": read(a.yomori / "LICENSE"),
                  "sdk/include/ycn_rdp.h": read(a.yomori / NATIVE / "ycn_rdp.h"),
                  "sdk/include/cjson/cJSON.h": read(a.vcpkg_install / "include/cjson/cJSON.h"),
                  "sdk/lib/ycn_rdp.lib": read(a.bridge_lib),
                  "sdk/lib/cjson.lib": read(a.vcpkg_install / "lib/cjson.lib"),
                  "native-deps.lock.json": read(a.yomori / "winui3/native-deps/native-deps.lock.json"),
                  "runtime-pe-verification.json": jb(report), "build-origin.json": jb(origins),
                  "abi-lock.json": lock_data()[0]})
    check_sdk(files)
    # Don't make the candidate visible until it has passed re-open and hash verification.
    with tempfile.TemporaryDirectory(prefix=".rdp-pack-", dir=a.out.parent) as tmp:
        dest = Path(tmp) / a.out.name
        compose_zip(files, dest)
        expected = sha(read(dest))
        read_zip(dest, expected)
        dest.rename(a.out)
    with a.out.with_suffix(".zip.sha256").open("x", encoding="ascii") as sink:
        sink.write(f"{expected}  {a.out.name}\n")
    print(f"{a.out.name}: {expected}")


def stage(a):
    files = read_zip(a.bundle, a.sha256)
    out = a.out
    need(not out.is_symlink() and not out.is_junction()
         and (not out.exists() or (out.is_dir() and not any(out.iterdir()))),
         "refusing to overlay a non-empty or linked directory")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".rdp-stage-", dir=out.parent) as tmp:
        pending = Path(tmp) / "payload"
        pending.mkdir()
        for name, data in files.items():
            if a.layout == "yomori":
                if not name.startswith("runtime/"):
                    continue
                name = PurePosixPath(name).name
            target = pending.joinpath(*PurePosixPath(name).parts)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        if out.exists():
            out.rmdir()
        pending.rename(out)
    print(f"validated {VERSION}; {a.layout} layout staged")


def verify_stage(a):
    """Verify every staged byte against the authorized bundle; allow consumer-owned extras."""
    files = read_zip(a.bundle, a.sha256)
    faults = []
    count = 0
    for name, data in sorted(files.items()):
        if a.layout == "yomori" and not name.startswith("runtime/"):
            continue
        if a.layout == "app" and not (name.startswith("runtime/") and name.endswith(".dll")):
            continue
        relative = PurePosixPath(name).name if a.layout in ("yomori", "app") else name
        path = a.out.joinpath(*PurePosixPath(relative).parts)
        count += 1
        if not path.is_file() or path.is_symlink():
            faults.append(f"missing or linked: {relative}")
        else:
            with path.open("rb") as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != sha(data):
                    faults.append(f"hash mismatch: {relative}")
    need(not faults, "staged files differ: " + "; ".join(faults))
    print(f"verified {count} files against {VERSION} bundle ({a.layout})")


def main(argv=None):
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="action", required=True)
    for name in ("audit", "pack"):
        a = sub.add_parser(name)
        a.add_argument("--yomori", type=Path, required=True)
        a.add_argument("--native", type=Path, required=True)
        a.add_argument("--mas", type=Path, required=name == "pack")
        if name == "audit":
            a.add_argument("--clean-load", action="store_true")
            a.add_argument("--windows-checkout-eol", action="store_true")
            a.add_argument("--json-out", type=Path)
        else:
            for flag in ("--bridge-lib", "--vcpkg-install", "--out"):
                a.add_argument(flag, type=Path, required=True)
    for action in ("stage", "verify-stage"):
        a = sub.add_parser(action)
        a.add_argument("--bundle", type=Path, required=True)
        a.add_argument("--sha256", required=True)
        a.add_argument("--layout", choices=("yomori", "sdk", "app") if action == "verify-stage"
                       else ("yomori", "sdk"), required=True)
        a.add_argument("--out", type=Path, required=True)
    n = p.parse_args(argv)
    try:
        if n.action == "audit":
            result = jb(audit(n.yomori, n.native, n.mas, n.clean_load, n.windows_checkout_eol))
            if n.json_out:
                n.json_out.write_bytes(result)
            print(result.decode(), end="")
        elif n.action == "pack":
            pack(n)
        elif n.action == "stage":
            stage(n)
        else:
            verify_stage(n)
    except (ValueError, OSError, KeyError, struct.error, zipfile.BadZipFile,
            subprocess.CalledProcessError) as exc:
        print(f"rdp-runtime: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
