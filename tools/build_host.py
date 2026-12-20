#!/usr/bin/env python3
"""Host builds of the C runtime: unit tests, golden vector test, crepe-sim.

  python tools/build_host.py test                 build + run C tests
  python tools/build_host.py sim <project> [-o exe] [--key FILE]
        build crepe-sim from <project>/src/*.c + <project>/src/rpc_table.c;
        --key: with the network link (protocol.md 12) and that key file
        (one line of 64 hex digits, `crepe key new`), run with --net-port

Compiler: $CREPE_CC or $CC if set (cl forces MSVC on Windows), else gcc/clang on PATH, else MSVC (located via vswhere).
CREPE_COVERAGE=1 adds clang source-based coverage flags (see tools/coverage.py);
CREPE_TEST_OUT overrides the build directory.
"""
import glob
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RT = os.path.join(ROOT, "runtime")
RT_SRC = [os.path.join(RT, "src", f) for f in ("crepe_frame.c", "crepe_core.c", "crepe_codec.c", "crepe_txq.c", "crepe_net.c")]
OUT = os.environ.get("CREPE_TEST_OUT") or os.path.join(ROOT, "build", "host")
COVERAGE = os.environ.get("CREPE_COVERAGE") == "1"


def msvc_env():
    cache = os.path.join(OUT, "msvc_env.json")
    if os.path.exists(cache):
        with open(cache) as f:
            return json.load(f)
    vswhere = os.path.expandvars(r"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe")
    path = subprocess.check_output([vswhere, "-latest", "-products", "*", "-requires",
                                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                    "-property", "installationPath"], text=True).strip()
    vcvars = os.path.join(path, "VC", "Auxiliary", "Build", "vcvars64.bat")
    penv = dict(os.environ)
    penv["PATH"] = os.path.dirname(vswhere) + os.pathsep + penv.get("PATH", "")
    out = subprocess.check_output('cmd /c ""%s" >nul && set"' % vcvars, text=True, shell=True, env=penv)
    env = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
    os.makedirs(OUT, exist_ok=True)
    with open(cache, "w") as f:
        json.dump(env, f)
    return env


def toolchain():
    cc = os.environ.get("CREPE_CC") or os.environ.get("CC")
    force_msvc = os.name == "nt" and cc in ("cl", "cl.exe", "msvc")
    if not force_msvc:
        cc = cc or shutil.which("gcc") or shutil.which("clang")
    if cc and not force_msvc:
        env = None
        # clang targeting MSVC needs the Windows SDK / CRT paths of vcvars
        if os.name == "nt" and "clang" in os.path.basename(cc).lower() and "INCLUDE" not in os.environ:
            env = msvc_env()
        return ("gcc", cc, env)
    if os.name == "nt":
        env = msvc_env()
        cl = shutil.which("cl.exe", path=env.get("PATH") or env.get("Path"))
        if not cl:
            sys.exit("MSVC found but cl.exe is not on its PATH")
        return ("msvc", cl, env)
    sys.exit("no C compiler found (set CC, or install gcc/clang/MSVC)")


def compile_exe(exe, sources, defines=(), includes=(), icon=False):
    kind, cc, env = toolchain()
    os.makedirs(os.path.dirname(exe), exist_ok=True)
    incs = [os.path.join(RT, "src")] + list(includes)
    if kind == "msvc":
        objdir = exe + ".obj.d"
        os.makedirs(objdir, exist_ok=True)
        cmd = [cc, "/nologo", "/std:c11", "/W4", "/WX", "/wd4996", "/O2", "/Fe:" + exe, "/Fo" + objdir + "\\"]
        cmd += ["/D" + d for d in defines] + ["/I" + i for i in incs] + list(sources) + ["ws2_32.lib"]
        res = os.path.join(ROOT, "assets", "icon", "crepe.res")
        if icon and os.path.isfile(res):  # the crepe icon (tools/make_icons.py); cl hands a .res to the linker
            cmd.append(res)
    else:
        cmd = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-o", exe]
        if COVERAGE:
            # clang only; CREPE_SIM_COVERAGE makes crepe-sim dump its profile while
            # running, because the tests stop it with a kill (no atexit)
            cmd += ["-O0", "-g", "-fprofile-instr-generate", "-fcoverage-mapping", "-DCREPE_SIM_COVERAGE"]
            if os.name == "nt":
                cmd += ["-D_CRT_SECURE_NO_WARNINGS"]
        else:
            cmd += ["-O2"]
        cmd += ["-D" + d for d in defines] + ["-I" + i for i in incs] + list(sources)
        if os.name == "nt":
            cmd.append("-lws2_32")
        else:
            cmd.append("-pthread")  # crepe-sim --parent watches on a thread
    r = subprocess.run(cmd, env=env, capture_output=True, text=True, errors="replace")
    if r.returncode != 0:
        sys.stdout.write(r.stdout + r.stderr)
        sys.exit("compile failed: " + exe)
    return exe


def exe_name(name):
    return os.path.join(OUT, name + (".exe" if os.name == "nt" else ""))


def cmd_test():
    t = os.path.join(ROOT, "tests", "c")
    common = RT_SRC + [os.path.join(t, "test_port.c")]
    builds = [
        # calls on a worker compiled in (the tests turn it on: crepe_call_async)
        ("test_runtime_full", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_CALL_TASK=1"]),
        ("test_runtime_avrlike", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_FRAME_MAX=64", "CREPE_RETAIN=0", "CREPE_LOG=0", "CREPE_I64=0", "CREPE_ARENA_SIZE=0",
          # the scheduler as an AVR build turns it on: one slot, 16 argument bytes
          "CREPE_STREAM_SLOTS=1", "CREPE_STREAM_ARGS=16"]),
        ("test_runtime_noreg", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_REG=0", "CREPE_MEM=0", "CREPE_STREAM_SLOTS=0"]),
        # the send queue off (crepe_log as before), and a small one
        ("test_runtime_notxq", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_TXQ=0"]),
        ("test_runtime_smallq", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_FRAME_MAX=64", "CREPE_TXQ_SIZE=100", "CREPE_ARENA_SIZE=64", "CREPE_HANDLES=4",
          "CREPE_CALL_TASK=1"]),
        ("test_runtime_nomem", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_MEM=0", "CREPE_FRAME_MAX=200"]),
        # largest FRAME_MAX whose raw frame (FRAME_MAX + 4) still fits crepe_len_t = uint8_t
        ("test_runtime_len8max", [os.path.join(t, "test_runtime.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_FRAME_MAX=251"]),
        ("test_vectors", [os.path.join(t, "test_vectors.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST"]),
        # the network link (protocol.md 12): auth.txt, handshake, link rules
        ("test_net", [os.path.join(t, "test_net.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_NET=1"]),
        # and over BLE (12.6): the slot after TCP's
        ("test_net_ble", [os.path.join(t, "test_net.c"), os.path.join(t, "test_rpc_table.c")],
         ["CREPE_PORT_HOST", "CREPE_NET=1", "CREPE_NET_BLE=1"]),
    ]
    failed = 0
    for name, extra, defs in builds:
        exe = compile_exe(exe_name(name), common + extra, defs)
        args = [exe] + ([os.path.join(ROOT, "tests", "vectors")] if name in ("test_vectors", "test_net", "test_net_ble") else [])
        r = subprocess.run(args, capture_output=True, text=True, errors="replace")
        print("== %s (exit %d)\n%s" % (name, r.returncode, (r.stdout + r.stderr).rstrip()))
        failed += r.returncode != 0
    if failed:
        sys.exit("%d C test program(s) failed" % failed)
    print("all C tests passed")


def key_c(key_file, out_dir):
    """The key file as C: `crepe_net_psk` (protocol.md 12.1).  A key file of
    any other shape than 64 hex digits is refused."""
    with open(key_file, encoding="ascii") as f:
        k = f.read().strip()
    if len(k) != 64 or any(c not in "0123456789abcdefABCDEF" for c in k):
        sys.exit("%s: a key file is one line of 64 hex digits (crepe key new)" % key_file)
    os.makedirs(out_dir, exist_ok=True)
    p = os.path.join(out_dir, "crepe_key.c")
    body = ", ".join("0x" + k[i:i + 2] for i in range(0, 64, 2))
    with open(p, "w", encoding="ascii", newline="\n") as f:
        f.write("/* generated from %s: the network key (do not commit) */\n"
                "#include <stdint.h>\nconst uint8_t crepe_net_psk[32] = {%s};\n"
                % (os.path.basename(key_file), body))
    return p


def cmd_sim(project, out, key=None):
    srcs = sorted(glob.glob(os.path.join(project, "src", "*.c")))
    if not any(s.endswith("rpc_table.c") for s in srcs):
        sys.exit("no src/rpc_table.c in %s (run `crepe bind` first)" % project)
    # the mock HAL (Arduino.h): a project's C files that call the Arduino API run too
    srcs += RT_SRC + [os.path.join(RT, "ports", "host", f) for f in ("crepe_port_host.c", "crepe_mock_arduino.c")]
    defs = ["CREPE_PORT_HOST", "CREPE_SIM=1", "CREPE_CALL_TASK=1"]
    if key:
        # the key given here, not the project's own copy (`crepe bind` writes
        # src/crepe_key.c too): one definition of crepe_net_psk
        srcs = [s for s in srcs if os.path.basename(s) != "crepe_key.c"]
        srcs.append(key_c(key, os.path.join(OUT, "sim-key")))
        defs.append("CREPE_NET=1")
    exe = compile_exe(out or exe_name("crepe-sim"), srcs, defs,
                      [os.path.join(RT, "ports", "host"), os.path.join(RT, "ports", "host", "mock"),
                       os.path.join(project, "src")], icon=True)
    print(exe)


def main():
    a = sys.argv[1:]
    if not a or a[0] not in ("test", "sim"):
        sys.exit(__doc__)
    if a[0] == "test":
        cmd_test()
    else:
        if len(a) < 2:
            sys.exit(__doc__)
        out = a[a.index("-o") + 1] if "-o" in a else None
        key = a[a.index("--key") + 1] if "--key" in a else None
        cmd_sim(os.path.abspath(a[1]), out, key)


if __name__ == "__main__":
    main()
