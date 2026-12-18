"""Check every runtime DLL in a newly built portable archive without executing it."""
from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path, PurePosixPath
from zipfile import ZipFile

p = ArgumentParser(description=__doc__)
p.add_argument("--runtime", type=Path, required=True)
p.add_argument("--sha256", required=True)
p.add_argument("--package", type=Path, required=True)
p.add_argument("--entry", choices=("Yomori.exe", "AUTO-MAS.exe"), required=True)
a = p.parse_args()
if sha256(a.runtime.read_bytes()).hexdigest() != a.sha256:
    raise SystemExit("Expected locked rc.2 runtime archive")
with ZipFile(a.runtime) as release, ZipFile(a.package) as package:
    sources = {PurePosixPath(name).name: name for name in release.namelist()
               if name.startswith("runtime/") and name.lower().endswith(".dll")}
    if len(sources) != 13 or "ycn_rdp.dll" not in sources:
        raise SystemExit("The runtime archive does not contain the 13 expected DLLs")
    names = [n for n in package.namelist() if not n.endswith("/")]
    if len(names) != len({n.casefold() for n in names}):
        raise SystemExit("The portable package contains ambiguous case-insensitive paths")
    entry = [n for n in names if PurePosixPath(n).name == a.entry and
             len(PurePosixPath(n).parts) <= 2]
    if len(entry) != 1:
        raise SystemExit("Missing or ambiguous portable application entry")
    base = PurePosixPath(entry[0]).parent
    if a.entry == "AUTO-MAS.exe":
        if str(base / "resources/auto-mas-runtime.exe") not in names:
            raise SystemExit("Missing bundled AUTO-MAS bootstrap Runtime")
        if str(base / "repo/.git/shallow") not in names:
            raise SystemExit("Missing pinned AUTO-MAS backend checkout")
        base = base / "resources/local-rdp"
        if str(base / "auto-mas-local-rdp.exe") not in names:
            raise SystemExit("Missing AUTO-MAS native RDP host")
    for name, source in sources.items():
        destination = str(base / name)
        if destination not in names or sha256(package.read(destination)).digest() != sha256(release.read(source)).digest():
            raise SystemExit("Portable archive mismatch: " + destination)
    print(f"{a.entry}: verified all {len(sources)} shared RDP DLLs in {a.package.name}")
