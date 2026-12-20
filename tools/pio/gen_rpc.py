# PlatformIO build script (design doc 4, "PlatformIO 연동"):
#   extra_scripts = pre:<path>/gen_rpc.py
#                   post:<path>/gen_rpc.py
# Runs `crepe bind` so that a plain `pio run` regenerates src/rpc_table.c and
# rpc_manifest.json.  The binder target follows the PlatformIO platform.
# crepe is looked up in $CREPE_BIN, then .pio/crepe-bin.txt (written by the
# CREPE extension, so the PlatformIO IDE's own builds find the same crepe),
# then PATH, then core/target/{release,debug} of any parent directory of the
# project (the repository layout), then the CREPE extension installed in VS
# Code (or an editor built on it).
#
# The PlatformIO IDE's IntelliSense run (target __idedata, after each change
# of platformio.ini) builds nothing: no binding then, and no error without
# crepe (user test: "crepe not found" in "PlatformIO: Project Configuration").  The
# extension copies this script into lib/crepe-runtime/ of a project (the SDK,
# tools/export_sdk.py).
#
# pre:  binds from the sources, so rpc_table.c exists when PlatformIO collects
#       the files to build (the toolchain is not set up yet at this point).
# post: also stamps the build ID into the ELF after the link (crepe build-id).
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

from SCons.Script import COMMAND_LINE_TARGETS  # noqa: E402

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

# nothing is built: IntelliSense, or an upload of the firmware already built
# (`-t nobuild`, the extension's F5 when no source changed)
IDE_ONLY = any(t in ("__idedata", "idedata", "nobuild") for t in COMMAND_LINE_TARGETS)

project = env.subst("$PROJECT_DIR")  # noqa: F821
TARGETS = {
    "atmelavr": "avr",
    "atmelmegaavr": "avr",
    "ststm32": "arm",
    "raspberrypi": "arm",
    "espressif32": "esp32",
    # Cortex-M only platforms (32-bit ARM EABI, as ststm32)
    "nordicnrf51": "arm",
    "nordicnrf52": "arm",
    "atmelsam": "arm",
    "siliconlabsefm32": "arm",
    "nxplpc": "arm",
    "freescalekinetis": "arm",
    "renesas-ra": "arm",
}
BIND_TARGETS = ("avr", "arm", "esp32", "host")
platform = env.subst("$PIOPLATFORM")  # noqa: F821
# any other platform (CREPE_PORT_GENERIC, review #5 M5): the ABI to bind
# for comes from platformio.ini, e.g. custom_crepe_target = arm
chosen = (env.GetProjectOption("custom_crepe_target", "") or "").strip()  # noqa: F821
if chosen and chosen not in BIND_TARGETS and not IDE_ONLY:
    sys.stderr.write(f"crepe: custom_crepe_target = {chosen}: use one of {', '.join(BIND_TARGETS)}\n")
    env.Exit(1)  # noqa: F821
target = chosen or TARGETS.get(platform)
if not target and not IDE_ONLY:
    # a wrong guess would bind with the wrong int size and only fail later
    sys.stderr.write(
        f"crepe: PlatformIO platform '{platform}' is not known (known: {', '.join(TARGETS)}). "
        f"Say which ABI to bind for in platformio.ini: custom_crepe_target = arm (32-bit ARM), "
        f"avr (8-bit AVR), esp32 (Xtensa, RISC-V) or host\n"
    )
    env.Exit(1)  # noqa: F821
exe = "crepe.exe" if os.name == "nt" else "crepe"


def hinted():
    # the crepe the extension last built this project with
    try:
        with open(os.path.join(project, ".pio", "crepe-bin.txt"), encoding="utf-8") as f:
            return f.read().strip() or None
    except OSError:
        return None


cands = [os.environ.get("CREPE_BIN"), hinted(), shutil.which("crepe")]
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
if not crepe and not IDE_ONLY:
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


GENERATED = ("rpc_table.c", "rpc_table_cpp.cpp", "crepe_key.c")

# the network link (docs/protocol.md 12): a project with a key file
# (`crepe key new`) builds the runtime with it; bind writes src/crepe_key.c.
# Without one, crepe_start_tcp() fails the build (crepe.h).
if os.path.isfile(os.path.join(project, "crepe.key")) and "CREPE_NET_SET" not in env:  # noqa: F821
    env["CREPE_NET_SET"] = True  # noqa: F821
    env.Append(CPPDEFINES=[("CREPE_NET", 1)])  # noqa: F821


def generated():
    src = os.path.join(project, "src")
    return {n for n in GENERATED if os.path.isfile(os.path.join(src, n))}


def refresh_checksum():
    # PlatformIO empties .pio/build at the next run (an upload with
    # `-t nobuild` included) when the project's file list differs from the
    # one in project.checksum, taken before this script ran: a file bind
    # created or removed is part of this build, so record it (user test:
    # F5 without changes found no firmware.bin)
    try:
        from platformio.project.helpers import compute_project_checksum

        config = env.GetProjectConfig()  # noqa: F821
        f = os.path.join(config.get("platformio", "build_dir"), "project.checksum")
        if os.path.isfile(f):
            with open(f, "w", encoding="utf8") as fp:
                fp.write(compute_project_checksum(config))
    except Exception as e:  # an older or newer PlatformIO: one full rebuild then
        sys.stderr.write("crepe: project.checksum not updated (%s)\n" % e)


def touch_cmake():
    # ESP-IDF builds src/ through CMake, whose file GLOB is taken again only
    # when CMake configures, which PlatformIO decides from the CMakeLists'
    # and sdkconfig's times: a generated file that appeared or went away
    # would be left out of, or still in, the build (review #6 M2)
    if "espidf" not in env.subst("$PIOFRAMEWORK"):  # noqa: F821
        return
    f = os.path.join(project, "src", "CMakeLists.txt")
    if os.path.isfile(f):
        os.utime(f, None)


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


def stamp_build_id(target, source, env):
    # the build ID the board sends in HELLO, written into the ELF before the
    # .bin/.hex is made from it (crepe build-id); without it the board says
    # "unknown" and names of variables are not used - not worth failing for
    elf = str(target[0])
    r = subprocess.run([crepe, "build-id", "--stamp", elf], capture_output=True, text=True, encoding="utf-8",
                       errors="replace")
    if r.returncode != 0:
        why = (r.stderr.strip().splitlines() or ["?"])[0] if r.returncode != 2 else "this crepe is older than the build ID"
        sys.stderr.write(f"crepe: no build ID in {os.path.basename(elf)}: {why}\n")
    return 0


# the post run: PROGNAME is the platform's by now (pre scripts run before it is set)
is_post = "CREPE_PRE_DONE" in env  # noqa: F821
if not IDE_ONLY and not is_post:
    # debug information in the ELF for crepe symbols: with LTO (Arduino AVR)
    # the link step makes the code, and without -g there it leaves none for
    # the project's sources (-g alone in build_flags is not enough).  Not
    # loaded on the board: the firmware's size does not change.  Without LTO
    # the link only copies the objects' DWARF, so -g there changes nothing
    # (review #11 L8); objects compiled without -g still have none.
    env.Append(LINKFLAGS=["-g"])  # noqa: F821
def stamp_first(nodes):
    # first among the ELF's post actions: a platform that makes its image in
    # one of them (the RP2040's UF2, registered by the platform before this
    # script runs) would otherwise copy the ELF before the ID is in it, and
    # the board would say "unknown" - no build check, no crash report
    for n in nodes:
        try:
            acts = n.get_executor().post_actions
        except Exception:  # noqa: BLE001 - SCons internals: keep the order then
            continue
        if len(acts) > 1:
            acts.insert(0, acts.pop())


if not IDE_ONLY and is_post:
    stamp_first(env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", env.VerboseAction(stamp_build_id, "crepe build-id")))  # noqa: F821

if IDE_ONLY:
    pass  # IntelliSense only: nothing is built
elif "CREPE_PRE_DONE" not in env:  # noqa: F821
    # pre: quiet when the post run follows and reports
    env["CREPE_PRE_DONE"] = True  # noqa: F821
    had = generated()
    bind([], quiet=post_listed())
    if generated() != had:
        refresh_checksum()
        touch_cmake()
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
