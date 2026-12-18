#!/usr/bin/env python3
"""Use original CI DLLs. Tiny COFF fixtures below are NOT link inputs."""
import argparse
import io
from pathlib import Path
import struct
import tempfile
import types
import unittest
import zipfile

import runtime as r


def fake_import(dll, names):
    stream = io.BytesIO()
    stream.write(b"!<arch>\n")
    for n in names:
        body = n.encode() + b"\0" + dll.encode() + b"\0"
        item = struct.pack("<HHHHIIHH", 0, 65535, 0, 0x8664, 0, len(body), 0, 0) + body
        stream.write(b"test/           " + b"0           " + b"0     " + b"0     " +
                     b"100644  " + str(len(item)).encode().ljust(10) + b"\x60\n")
        stream.write(item)
        if len(item) & 1:
            stream.write(b"\n")
    return stream.getvalue()


class RuntimeOffline(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.payload = {f: b"test-only fixture\n" for f in r.FILES}
        for n in r.NATIVE_FILES:
            self.payload["runtime/" + n] = r.read(native / n)
        self.payload["sdk/lib/ycn_rdp.lib"] = fake_import("ycn_rdp.dll", sorted(r.lock_data()[1]))
        self.payload["abi-lock.json"] = r.lock_data()[0]
        self.payload["sdk/lib/cjson.lib"] = fake_import("cjson.dll", ["cJSON_Parse"])
        self.zip = self.root / "test-only.zip"
        r.compose_zip(self.payload, self.zip)
        self.digest = r.sha(self.zip.read_bytes())

    def stage(self, layout="sdk", out=None, bundle=None, sha=None):
        r.stage(types.SimpleNamespace(bundle=bundle or self.zip, sha256=sha or self.digest,
                                      out=out or self.root / layout, layout=layout))

    def test_both_outputs_are_byte_identical(self):
        self.stage(layout="yomori")
        self.stage(layout="sdk")
        for n in r.NATIVE_FILES:
            self.assertEqual((self.root / "yomori" / n).read_bytes(),
                             (self.root / "sdk/runtime" / n).read_bytes())
        self.assertTrue((self.root / "sdk/sdk/include/ycn_rdp.h").is_file())

    def test_outer_sha_tamper(self):
        out = self.root / "unwritten"
        with self.assertRaisesRegex(ValueError, "SHA256 mismatch"):
            self.stage(out=out, sha="0"*64)
        self.assertFalse(out.exists())

    def test_nested_file_tamper(self):
        altered = self.root / "altered.zip"
        with zipfile.ZipFile(self.zip) as src, zipfile.ZipFile(altered, "w") as dst:
            for name in src.namelist():
                data = src.read(name)
                dst.writestr(name, data + b"x" if name == "licenses/freerdp.txt" else data)
        with self.assertRaisesRegex(ValueError, "file hash mismatch"):
            self.stage(bundle=altered, sha=r.sha(altered.read_bytes()))

    def test_unknown_path_rejected(self):
        with zipfile.ZipFile(self.zip, "a") as edit:
            edit.writestr("../outside.dll", b"x")
        with self.assertRaisesRegex(ValueError, "unexpected or duplicate ZIP entry"):
            self.stage(sha=r.sha(self.zip.read_bytes()))
        self.assertFalse((self.root / "outside.dll").exists())

    def test_nonempty_output_remains_untouched(self):
        out = self.root / "existing"
        out.mkdir()
        marker = out / "other-run.dll"
        marker.write_bytes(b"do not touch")
        with self.assertRaisesRegex(ValueError, "non-empty"):
            self.stage(out=out)
        self.assertEqual(marker.read_bytes(), b"do not touch")

    def test_missing_export_is_rejected(self):
        target = self.root / "missing.zip"
        self.payload["sdk/lib/ycn_rdp.lib"] = fake_import("ycn_rdp.dll", ["ycn_rdp_connect_ex2"])
        r.compose_zip(self.payload, target)
        with self.assertRaisesRegex(ValueError, "missing bridge SDK import"):
            self.stage(bundle=target, sha=r.sha(target.read_bytes()))

    def test_manifest_version_rejected(self):
        altered = self.root / "old.zip"
        with zipfile.ZipFile(self.zip) as src, zipfile.ZipFile(altered, "w") as dst:
            for name in src.namelist():
                data = src.read(name)
                if name == "manifest.json":
                    m = r.jd(data)
                    m["version"] = "0.1.0-rc.1"
                    data = r.jb(m)
                dst.writestr(name, data)
        with self.assertRaisesRegex(ValueError, "unexpected source/version/architecture"):
            self.stage(bundle=altered, sha=r.sha(altered.read_bytes()))

    def test_stale_lock_rejected_even_with_valid_outer_hash(self):
        target = self.root / "old-lock.zip"
        self.payload["abi-lock.json"] = b'{"schema": 1, "bridge_decode_abi": 2}'
        r.compose_zip(self.payload, target)
        with self.assertRaisesRegex(ValueError, "bundle ABI lock differs"):
            self.stage(bundle=target, sha=r.sha(target.read_bytes()))

    def test_checks_all_staged_dlls_not_just_bridge_and_freerdp(self):
        out = self.root / "native"
        self.stage(layout="yomori", out=out)
        args = types.SimpleNamespace(bundle=self.zip, sha256=self.digest, out=out, layout="yomori")
        r.verify_stage(args)
        (out / "swresample-7.dll").write_bytes(b"replaced")
        (out / "z.dll").unlink()
        with self.assertRaisesRegex(ValueError, r"hash mismatch: swresample-7.dll; missing or linked: z.dll"):
            r.verify_stage(args)

    def test_stage_commit_failure_never_exposes_partial_files(self):
        from unittest.mock import patch
        out = self.root / "not-committed"
        with patch.object(Path, "rename", side_effect=OSError("injected commit failure")):
            with self.assertRaisesRegex(OSError, "injected commit failure"):
                self.stage(out=out)
        self.assertFalse(out.exists())
        self.assertFalse(list(self.root.glob(".rdp-stage-*")))

    def test_duplicate_entry_casefold_rejected(self):
        with zipfile.ZipFile(self.zip, "a") as edit:
            edit.writestr("RUNTIME/Z.DLL", b"x")
        with self.assertRaisesRegex(ValueError, "unexpected or duplicate ZIP entry"):
            self.stage(sha=r.sha(self.zip.read_bytes()))

    def test_stale_native_dependency_rejected(self):
        target = self.root / "stale-runtime.zip"
        key = "runtime/ycn_rdp.capabilities.json"
        cap = r.jd(self.payload[key])
        cap["ffmpeg_version"] = "0.0.0"
        self.payload[key] = r.jb(cap)
        r.compose_zip(self.payload, target)
        with self.assertRaisesRegex(ValueError, "unexpected capabilities baseline"):
            self.stage(bundle=target, sha=r.sha(target.read_bytes()))

    def test_stale_architecture_rejected(self):
        target = self.root / "arch.zip"
        image = bytearray(self.payload["runtime/ycn_rdp.dll"])
        pe = struct.unpack_from("<I", image, 0x3c)[0]
        struct.pack_into("<H", image, pe+4, 0x014c)
        self.payload["runtime/ycn_rdp.dll"] = bytes(image)
        r.compose_zip(self.payload, target)
        with self.assertRaisesRegex(ValueError, "not an AMD64 PE"):
            self.stage(bundle=target, sha=r.sha(target.read_bytes()))


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--native", type=Path, required=True)
    native = p.parse_args().native
    unittest.main(argv=["test_offline.py", "-v"])
