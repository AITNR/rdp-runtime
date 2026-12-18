"""Confirm the delivered FFmpeg DLL's built-in license and configure flags."""
import ctypes
from pathlib import Path
import shlex
import sys

directory = Path(sys.argv[1]).resolve()
matches = sorted(directory.glob("avutil-*.dll"))
if len(matches) != 1:
    raise SystemExit("Expected exactly one shipped avutil DLL")
dll = ctypes.WinDLL(str(matches[0]), winmode=0x100 | 0x1000)
for name in ("avutil_configuration", "avutil_license"):
    symbol = getattr(dll, name)
    symbol.argtypes = []
    symbol.restype = ctypes.c_char_p
configuration = dll.avutil_configuration().decode("ascii")
license_name = dll.avutil_license().decode("ascii")
flags = set(shlex.split(configuration))
print(f"FFmpeg license: {license_name}")
print(f"FFmpeg configuration: {configuration}")
if not license_name.startswith("LGPL version 2.1"):
    raise SystemExit("Unexpected FFmpeg binary license")
if any(flag == bad or flag.startswith(bad + "=")
       for flag in flags for bad in ("--enable-gpl", "--enable-nonfree", "--enable-version3")):
    raise SystemExit("Unexpected FFmpeg license-affecting option")
if "--enable-shared" not in flags:
    raise SystemExit("Expected a dynamically linked FFmpeg build")
