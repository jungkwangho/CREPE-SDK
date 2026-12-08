# PlatformIO build script (design doc 4, "PlatformIO 연동"):
#   extra_scripts = pre:<path>/gen_rpc.py
#                   post:<path>/gen_rpc.py
# Runs `crepe bind` so that a plain `pio run` regenerates src/rpc_table.c and
# rpc_manifest.json.  The binder target follows the PlatformIO platform.
# crepe is looked up in $CREPE_BIN, then PATH, then core/target/{release,debug}
# of any parent directory of the project (the repository layout), then the
# CREPE extension installed in VS Code (or an editor built on it).  The
# extension copies this script into lib/crepe-runtime/ of a project (the SDK,
# tools/export_sdk.py).
#
# pre:  binds from the sources, so rpc_table.c exists when PlatformIO collects
#       the files to build (the toolchain is not set up yet at this point).
# post: the toolchain and the build flags are known: every header of src/ and
#       include/ goes through the board's preprocessor (`-dM -E`, the build's
#       -D flags and include paths), and crepe binds again with those macro
#       values, so array sizes like `char name[NAME_LEN]` follow -D flags and
#       #ifdef branches (review C5).  SCons reads file contents only when it
#       builds, so the rewritten rpc_table.c is the one compiled.  Without the
#       post line the pre bind alone stands, as before.
import glob
import os
import shutil
import subprocess
import sys

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

project = env.subst("$PROJECT_DIR")  # noqa: F821
TARGETS = {"atmelavr": "avr", "atmelmegaavr": "avr", "ststm32": "arm", "raspberrypi": "arm", "espressif32": "esp32"}
platform = env.subst("$PIOPLATFORM")  # noqa: F821
if platform not in TARGETS:
    # a wrong guess would bind with the wrong int size and only fail later
    sys.stderr.write(f"crepe: PlatformIO platform '{platform}' is not supported (known: {', '.join(TARGETS)})\n")
    env.Exit(1)  # noqa: F821
target = TARGETS[platform]
exe = "crepe.exe" if os.name == "nt" else "crepe"

cands = [os.environ.get("CREPE_BIN"), shutil.which("crepe")]
d = os.path.abspath(project)
while True:
    # release and debug both built: the newer one (an old build may not
    # know the options this script passes)
    builds = [p for p in (os.path.join(d, "core", "target", prof, exe) for prof in ("release", "debug")) if os.path.isfile(p)]
    cands += sorted(builds, key=os.path.getmtime, reverse=True)
    parent = os.path.dirname(d)
    if parent == d:
        break
    d = parent
# the extension's own crepe (bin/ of the VSIX), newest first
home = os.path.expanduser("~")
exts = []
for editor in (".vscode", ".vscode-insiders", ".vscode-server", ".cursor", ".windsurf"):
    exts += glob.glob(os.path.join(home, editor, "extensions", "jungkwangho.crepe-*", "bin", exe))
cands += sorted(exts, key=os.path.getmtime, reverse=True)
crepe = next((c for c in cands if c and os.path.isfile(c)), None)
if not crepe:
    sys.stderr.write("gen_rpc.py: crepe not found: install the CREPE extension for VS Code, or set CREPE_BIN to the crepe program\n")
    env.Exit(1)  # noqa: F821


def bind(extra, quiet):
    # crepe writes UTF-8 whatever the console code page (cp949 on Korean Windows)
    r = subprocess.run([crepe, "bind", "--project", project, "--target", target] + extra, capture_output=True,
                       text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0 or not quiet:
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
    if r.returncode != 0:
        env.Exit(1)  # noqa: F821


def headers():
    for sub in ("src", "include"):
        root = os.path.join(project, sub)
        for dirpath, dirs, files in os.walk(root):
            dirs[:] = [x for x in dirs if not x.startswith(".")]
            for f in sorted(files):
                ext = os.path.splitext(f)[1].lower()
                if ext in (".h", ".hpp", ".hh", ".hxx"):
                    yield os.path.join(dirpath, f), ext != ".h"


def build_defines():
    """Macro values of the real build, from every project header; a name
    whose value differs between headers is left out (crepe then falls back to
    the sources for it).  None when no header could be preprocessed."""
    inc = ["-I" + os.path.join(project, "src"), "-I" + os.path.join(project, "include")]
    seen, bad, ok = {}, set(), False
    for path, cpp in headers():
        tool = "$CXX $CXXFLAGS" if cpp else "$CC $CFLAGS"
        cmd = [str(a) for a in env.subst_list(tool + " $CCFLAGS $_CPPDEFFLAGS $_CPPINCFLAGS")[0]]  # noqa: F821
        cmd += inc + ["-dM", "-E", "-x", "c++" if cpp else "c", path]
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60)
        except (OSError, subprocess.TimeoutExpired):
            continue
        if r.returncode != 0:
            continue  # e.g. a header that needs another one first: its sources still count
        ok = True
        for line in r.stdout.splitlines():
            parts = line.split(None, 2)
            if len(parts) < 2 or parts[0] != "#define" or "(" in parts[1]:
                continue
            name, value = parts[1], parts[2].strip() if len(parts) > 2 else ""
            if name in seen and seen[name] != value:
                bad.add(name)
            seen[name] = value
    if not ok:
        return None
    return "".join(f"#define {k} {v}\n" for k, v in sorted(seen.items()) if k not in bad)


def post_listed():
    try:
        scripts = env.GetProjectOption("extra_scripts", [])  # noqa: F821
    except Exception:
        return False
    if isinstance(scripts, str):
        scripts = scripts.split()
    return any(s.strip().startswith("post:") and s.strip().endswith("gen_rpc.py") for s in scripts)


if "CREPE_PRE_DONE" not in env:  # noqa: F821
    # pre: quiet when the post run follows and reports
    env["CREPE_PRE_DONE"] = True  # noqa: F821
    bind([], quiet=post_listed())
elif not any(True for _ in headers()):
    bind([], quiet=False)  # no header to take macro values from
else:
    listing = build_defines()
    if listing is None:
        sys.stderr.write("crepe: the project headers did not go through the preprocessor; "
                         "array sizes come from the sources' #defines only\n")
        bind([], quiet=False)
    else:
        out = os.path.join(env.subst("$BUILD_DIR"), "crepe_defines.h")  # noqa: F821
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "w", encoding="utf-8") as f:
            f.write(listing)
        bind(["--defines", out], quiet=False)
