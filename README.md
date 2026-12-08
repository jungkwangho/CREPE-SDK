# CREPE SDK

What a firmware project needs to use **CREPE** (C Read-Eval Print (Loop) Environment): call the C functions on your microcontroller board from a shell on the PC, one line at a time.

```c
> led(1)
> int t = read_temp();
> pwm_set(9, t / 2)
```

The shell is the **CREPE extension for VS Code** ([Visual Studio Marketplace](https://marketplace.visualstudio.com/items?itemName=JungKwangHo.CREPE)). This repository holds the parts that go into your firmware project:

| Path | What |
|---|---|
| `runtime/` | The CREPE runtime, a PlatformIO library (C99): `crepe_begin()`, `crepe_poll()`, the link to the PC |
| `tools/pio/gen_rpc.py` | The Binder build script: finds your functions and generates the call table at every build |
| `tools/build_host.py` | Builds the simulator (`crepe-sim`), to run your C code on the PC without a board |
| `examples/` | Projects for RP2040, ESP32, AVR (Uno, Nano, Pro Micro), STM32 and the simulator |

[한국어 설명은 아래에 있습니다.](#한국어)

## With VS Code (the easy way)

Install the CREPE extension, then from the command palette:

- **CREPE: Create Example Project…** — copies one of the examples into a folder of your choice, ready to build.
- **CREPE: Add CREPE to This Project** — adds the runtime and the Binder script to your own PlatformIO project.

The extension carries a copy of this SDK that matches its own `crepe` program.

## By hand

1. Copy `runtime/` to your project as `lib/crepe-runtime/`, and `tools/pio/gen_rpc.py` into that folder.
2. Add the Binder script to `platformio.ini`:
   ```ini
   [env]
   extra_scripts = pre:lib/crepe-runtime/gen_rpc.py
       post:lib/crepe-runtime/gen_rpc.py
   ```
   An `[env:…]` section with its own `extra_scripts` needs these two lines too.
3. Call the runtime from your sketch:
   ```c
   #include <crepe.h>

   void setup() { crepe_begin(115200); }
   void loop()  { crepe_poll(); }
   ```
4. Write your functions in `src/` and build. The Binder needs the `crepe` program: it looks in `$CREPE_BIN`, `PATH` and the installed VS Code extension.

The runtime and the `crepe` program speak one protocol: use the runtime of the same release as your extension.

Supported PlatformIO platforms: `atmelavr`, `atmelmegaavr`, `ststm32` (Arduino and STM32Cube), `raspberrypi`, `espressif32`.

## License

MIT (see `LICENSE`). The runtime is compiled into your firmware; ship it freely. The VS Code extension and the `crepe` program are free to use under their own license.

---

## 한국어

**CREPE**(C Read-Eval Print (Loop) Environment)는 보드의 C 함수를 PC의 셸에서 한 줄씩 바로 호출하게 해 줍니다. 셸은 **VS Code용 CREPE 확장**([마켓플레이스](https://marketplace.visualstudio.com/items?itemName=JungKwangHo.CREPE))이고, 이 저장소에는 펌웨어 프로젝트에 들어가는 부분이 있습니다.

| 경로 | 내용 |
|---|---|
| `runtime/` | CREPE 런타임, PlatformIO 라이브러리(C99): `crepe_begin()`, `crepe_poll()`, PC와의 통신 |
| `tools/pio/gen_rpc.py` | Binder 빌드 스크립트: 빌드할 때마다 함수를 찾아 호출 표를 만듦 |
| `tools/build_host.py` | 시뮬레이터(`crepe-sim`) 빌드: 보드 없이 PC에서 C 코드를 돌림 |
| `examples/` | RP2040, ESP32, AVR(Uno, Nano, Pro Micro), STM32, 시뮬레이터 예제 |

### VS Code에서 (쉬운 방법)

CREPE 확장을 설치하고 명령 팔레트에서:

- **CREPE: 예제 프로젝트 만들기…** — 예제 하나를 원하는 폴더에 복사해 바로 빌드할 수 있게 합니다.
- **CREPE: 이 프로젝트에 CREPE 추가** — 내 PlatformIO 프로젝트에 런타임과 Binder 스크립트를 넣습니다.

확장에는 자기 `crepe` 프로그램과 맞는 이 SDK의 사본이 들어 있습니다.

### 손으로

1. `runtime/`을 프로젝트의 `lib/crepe-runtime/`으로 복사하고, `tools/pio/gen_rpc.py`를 그 폴더에 넣습니다.
2. `platformio.ini`에 Binder 스크립트를 넣습니다.
   ```ini
   [env]
   extra_scripts = pre:lib/crepe-runtime/gen_rpc.py
       post:lib/crepe-runtime/gen_rpc.py
   ```
   `extra_scripts`를 따로 가진 `[env:…]` 섹션에도 이 두 줄이 있어야 합니다.
3. 스케치에서 런타임을 부릅니다. `setup()`에서 `crepe_begin(115200)`, `loop()`에서 `crepe_poll()`.
4. `src/`에 함수를 쓰고 빌드합니다. Binder는 `crepe` 프로그램을 `$CREPE_BIN`, `PATH`, 설치된 VS Code 확장 순으로 찾습니다.

런타임과 `crepe`는 같은 프로토콜을 쓰므로, 확장과 같은 릴리스의 런타임을 쓰십시오.

### 라이선스

MIT(`LICENSE`). 런타임은 펌웨어에 들어가므로 자유롭게 배포해도 됩니다. VS Code 확장과 `crepe` 프로그램은 각자의 라이선스로 무료로 쓸 수 있습니다.
