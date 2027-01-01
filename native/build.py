"""Builds CoopSync's DLL (dlls/main.dll of the mod) into out/main.dll.

    py -3 build.py <path to UE4SS.dll> [<copy the DLL here> [<version, X.Y.Z or X.Y.Z-nN>]]

Needs the MSVC build tools, nothing else. The DLL links against names listed in
src/ue4ss.def; every one of them must be in the given UE4SS.dll (package.py
passes the pinned UE4SS release it ships).
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "out"
ZLIB = [HERE / "vendor/zlib" / f"{n}.c" for n in ("adler32", "crc32", "deflate", "inflate", "inftrees", "inffast", "trees", "zutil")]
LIBS = [f"{n}.lib" for n in ("ws2_32", "winhttp", "bcrypt", "user32", "shell32", "ole32", "advapi32")]
DLL = OUT / "main.dll"
FLAGS = "/nologo /std:c++latest /O2 /MD /EHsc /W4 /WX /wd4324 /utf-8 /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN".split()
NET_FLAGS = ["/EHa" if f == "/EHsc" else f for f in FLAGS]  # net_fault.hpp says why

# Shown under Properties > Details, so the file says what it is.
VERSION_RC = """#include <winver.h>
VS_VERSION_INFO VERSIONINFO
FILEVERSION {numbers}
PRODUCTVERSION {numbers}
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_DLL
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "Caretakers Multiplayer"
      VALUE "ProductName", "Caretakers Multiplayer"
      VALUE "FileDescription", "Caretakers Multiplayer game module (CoopSync)"
      VALUE "FileVersion", "{version}"
      VALUE "ProductVersion", "{version}"
      VALUE "OriginalFilename", "main.dll"
      VALUE "LegalCopyright", "Open source, GPL-3.0"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x0409, 0x04B0
  END
END
"""

_env = None


def msvc_env():
    global _env
    if _env is None:
        where = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        root = subprocess.check_output([where, "-latest", "-products", "*", "-property", "installationPath"], text=True).strip()
        vcvars = Path(root) / "VC/Auxiliary/Build/vcvars64.bat"
        env = dict(os.environ, PATH=f"{where.parent};{os.environ['PATH']}")  # vcvars64 looks for vswhere
        out = subprocess.check_output(f'"{vcvars}" >nul && set', shell=True, text=True, errors="replace", env=env)
        _env = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
    return _env


def run(*args, cwd=OUT):
    env = msvc_env()
    tool = shutil.which(args[0], path=env.get("Path") or env.get("PATH"))
    done = subprocess.run([tool, *map(str, args[1:])], cwd=cwd, env=env, capture_output=True, text=True, errors="replace")
    if done.returncode:
        sys.exit(done.stdout + done.stderr)
    return done.stdout


def exports(dll):
    return set(re.findall(r"^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(\S+)", run("dumpbin", "/nologo", "/exports", dll), re.M))


def wanted():
    return (HERE / "src/ue4ss.def").read_text().split("EXPORTS")[1].split()


def version_rc(version):
    """X.Y.Z, or a nightly X.Y.Z-nN, whose N becomes the fourth number."""
    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)(?:-n(\d+))?", version)
    if not m:
        sys.exit(f"Not a version number: {version}")
    numbers = m.groups("0")
    return VERSION_RC.format(numbers=",".join(numbers), version=version)


def zlib_objects():
    done = [OUT / f"{c.stem}.obj" for c in ZLIB]
    if not all(o.exists() for o in done):
        run("cl", "/nologo", "/c", "/O2", "/MD", "/W0", *ZLIB)
    return done


def build_netcli(asan=False):
    """The network part as a program with coopnet.py's command line, for native/test/net.
    asan: stops at the first wrong memory access and says where (NETCLI_ASAN=1 for the tests)."""
    where = OUT / "asan" if asan else OUT
    where.mkdir(parents=True, exist_ok=True)
    exe = where / "netcli.exe"
    sources = [HERE / "test/netcli.cpp", *(HERE / "src").glob("net_*.hpp")]
    if not exe.exists() or exe.stat().st_mtime < max(s.stat().st_mtime for s in sources):
        extra = ["/fsanitize=address", "/Zi", "/W0", "/WX-"] if asan else []
        run("cl", *NET_FLAGS, "/DNET_FAULT_TEST", *extra, HERE / "test/netcli.cpp", *(ZLIB if asan else zlib_objects()), "/Fe:netcli.exe", "/link", *LIBS, cwd=where)
        if asan:
            asan_runtime(where)
    return exe


def asan_runtime(where):
    shutil.copy(Path(msvc_env()["VCToolsInstallDir"]) / "bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll", where)


def build_netfuzz():
    """native/test/fuzz.py's program."""
    where = OUT / "fuzz"
    where.mkdir(parents=True, exist_ok=True)
    run("cl", *NET_FLAGS, "/fsanitize=address", "/fsanitize=fuzzer", "/Zi", "/W0", "/WX-", HERE / "test/netfuzz.cpp", *ZLIB, "/Fe:netfuzz.exe", "/link", *LIBS, cwd=where)
    asan_runtime(where)
    return where / "netfuzz.exe"


def build(ue4ss_dll, dest=None, version="0.0.0", faults=False):
    """faults: a DLL for tests, in out/faults, that can be told to make a memory fault."""
    OUT.mkdir(exist_ok=True)
    missing = set(wanted()) - exports(ue4ss_dll)
    if missing:
        sys.exit("This UE4SS.dll lacks:\n" + "\n".join(sorted(missing)))
    run("lib", "/nologo", "/machine:x64", f"/def:{HERE / 'src/ue4ss.def'}", "/out:ue4ss.lib")
    (OUT / "version.rc").write_text(version_rc(version), encoding="ascii")
    run("rc", "/nologo", "/fo", "version.res", "version.rc")
    run("cl", *NET_FLAGS, *(["/DNET_FAULT_TEST"] if faults else []), "/c", HERE / "src/net.cpp")
    dll = OUT / "faults/main.dll" if faults else DLL
    dll.parent.mkdir(exist_ok=True)
    run("cl", *FLAGS, "/LD", HERE / "src/main.cpp", "net.obj", *zlib_objects(), f"/Fe:{dll}", "/link", "ue4ss.lib", "version.res", *LIBS)
    if dest:
        Path(dest).mkdir(parents=True, exist_ok=True)
        shutil.copy(dll, Path(dest) / "main.dll")
    print(f"Built {dll}")
    return dll


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3, 4):
        sys.exit(__doc__)
    build(Path(sys.argv[1]).resolve(), *sys.argv[2:])
