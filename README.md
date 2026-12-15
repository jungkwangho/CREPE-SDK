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
| `examples/` | Projects for RP2040, ESP32, AVR (Uno, Nano, Pro Micro), STM32, the Arduino UNO R4 Minima and the simulator |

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

Ready-made ports: the Arduino framework (`atmelavr`, `atmelmegaavr`, `ststm32`, `raspberrypi`, `espressif32`, `renesas-ra`), STM32Cube (Nucleo-F401RE), ESP-IDF and Zephyr.

With the Arduino-Pico core (RP2040) and on the UNO R4 Minima a hard fault leaves a crash report: the board restarts and the shell shows on the next connection where and why it stopped (with the ELF; `crash_now(1)` in `examples/rp2040_zero` and `examples/uno_r4_minima` tries it). CREPE then defines the core's weak hard fault handler (`isr_hardfault`, `HardFault_Handler`); `-DCREPE_NO_CRASH_DUMP` turns it off. With the ELF the shell also knows the firmware's enum constants by name (`mode = MODE_ON`; constants of a namespace's or class's enum by their bare name too, and a name two enums give different values is refused).

**Registers by name**: with the chip's SVD file (the vendor's register description) the shell reads and writes the peripheral registers: `%reg` lists the peripherals, `%reg GPIOA` reads its registers, `%reg GPIOA.ODR` shows a register with its fields, `%reg GPIOA.ODR.ODR5 = 1` changes one field (read, changed, written back; flags cleared by writing 1 are written back as 0), `%reg GPIOA.MODER.MODER5 = Output` takes the field's named values, and `%reg 0x40020014/16` works without an SVD. A register whose read changes it (a FIFO, a flag cleared on read) is read only when asked with `!` (`%reg USART1.DR!`). The extension's **Registers** view watches registers, peripherals or single fields by name while the firmware runs (read after each shell line and every `crepe.boardVarsInterval` ms while it is visible) and changes a register or a field on a click. F5 in VS Code gives the shell the PlatformIO board's SVD (STM32, RP2040, UNO R4), else the one `.svd` file in the project folder or the `crepe.svd` setting; `%svd FILE` loads one by hand. The board allows only its chip's peripheral address ranges (`CREPE_REG_RANGES`); on Cortex-M3/M4/M7/M33 an address where nothing answers gives a bus error message, on Cortex-M0+ and the ESP32 chips it restarts the board. The read guard is only as good as the SVD file: many files (STM32's among them) do not mark the registers whose read clears a flag or takes a byte from a FIFO, so `%reg PERIPH`, which reads every readable register, can clear flags, and the Registers view does that at every refresh; and the UART or USB that carries CREPE is in these ranges too. AVR: off unless `-DCREPE_REG=1`.

**ESP-IDF** (`idf.py`, 5.3 or later): copy `runtime/` to your project's `components/crepe/`, then in `main/CMakeLists.txt` add `REQUIRES crepe` (when it lists requirements) and `crepe_bind()` after `idf_component_register`, and call `crepe_start(115200)` in `app_main()`. Example: `examples/esp_idf`. On the ESP32 chips (ESP-IDF and Arduino-ESP32) a crash leaves ESP-IDF's core dump in flash, and the shell shows where and why the board stopped on the next connection (with the ELF), then erases it. Arduino-ESP32 has it on; an ESP-IDF project needs `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y` and a coredump partition, as in the example's `sdkconfig.defaults` and `partitions.csv`. `-DCREPE_NO_CRASH_DUMP` turns it off. Both ESP32 examples have `crash_now(1)` to try it.

With ESP-IDF and Zephyr, `crepe_bind()` creates `src/rpc_table.c` and `src/rpc_table_cpp.cpp` as stand-ins when CMake configures, and crepe bind fills them in during the build; leave both files in `src/`.

**Zephyr** (4.x, `west build`): copy `runtime/` to your application's `crepe/` and add it before `find_package(Zephyr)` with `list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/crepe)`; call `crepe_bind(app)` after `target_sources(app ...)`, set `CONFIG_CREPE=y` in `prj.conf` (and turn the console off when CREPE uses its UART), and call `crepe_start(115200)` in `main()`. The link is the devicetree's `chosen crepe,uart`, else `zephyr,console`. Example: `examples/zephyr` (ESP32 chips; RP2040 and the Arduino UNO R4 Minima over USB CDC ACM — the R4 needs the hal_renesas module and is uploaded through its DFU bootloader with dfu-util, `build/<board>/zephyr/crepe_dfu.bin`). In VS Code, **CREPE: Add CREPE to This Project** makes these changes, and F5 builds with `west`, flashes and connects. On Cortex-M and the ESP32 chips (built for the ESP32, ESP32-C3 and ESP32-S3; other Espressif chips untried) a fault leaves a crash report (on the ESP32-C3 Zephyr leaves the memory protection off unless MCUboot loads the app, so a read or write through NULL does not fault and leaves none: set `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=y`, as `examples/zephyr/socs/esp32c3.conf` does and **Add CREPE to This Project** writes into `socs/esp32c3.conf`, not together with `CONFIG_RISCV_PMP`) the shell shows on the next connection (with the ELF); CREPE then defines `k_sys_fatal_error_handler()`, so an application that has its own sets `CONFIG_CREPE_CRASH_DUMP=n` (otherwise the link fails after updating CREPE).

**Any other framework, or none** (pico-sdk, bare metal): copy `runtime/templates/crepe_port.c` to your `src/` and fill in its four functions with your serial code: receive a byte, send a byte, end of frame, a microsecond counter. Then call `crepe_init()` once and `crepe_poll()` often. The template explains the rest.

## License

Mozilla Public License 2.0 (see `LICENSE`). The runtime is compiled into your firmware: you may ship that firmware under any license, closed source included. If you change the SDK's own files and distribute them (in source or inside firmware), make those changed files available under MPL-2.0. The VS Code extension and the `crepe` program are free to use under their own license.

---

## 한국어

**CREPE**(C Read-Eval Print (Loop) Environment)는 보드의 C 함수를 PC의 셸에서 한 줄씩 바로 호출하게 해 줍니다. 셸은 **VS Code용 CREPE 확장**([마켓플레이스](https://marketplace.visualstudio.com/items?itemName=JungKwangHo.CREPE))이고, 이 저장소에는 펌웨어 프로젝트에 들어가는 부분이 있습니다.

| 경로 | 내용 |
|---|---|
| `runtime/` | CREPE 런타임, PlatformIO 라이브러리(C99): `crepe_begin()`, `crepe_poll()`, PC와의 통신 |
| `tools/pio/gen_rpc.py` | Binder 빌드 스크립트: 빌드할 때마다 함수를 찾아 호출 표를 만듦 |
| `tools/build_host.py` | 시뮬레이터(`crepe-sim`) 빌드: 보드 없이 PC에서 C 코드를 돌림 |
| `examples/` | RP2040, ESP32, AVR(Uno, Nano, Pro Micro), STM32, Arduino UNO R4 Minima, 시뮬레이터 예제 |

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

미리 만든 포트: Arduino 프레임워크(`atmelavr`, `atmelmegaavr`, `ststm32`, `raspberrypi`, `espressif32`, `renesas-ra`), STM32Cube(Nucleo-F401RE), ESP-IDF, Zephyr.

Arduino-Pico 코어(RP2040)와 UNO R4 Minima에서는 하드 폴트가 멈춤 기록을 남깁니다. 보드가 다시 시작되고, 다음 연결 때 셸이 멈춘 곳과 이유를 보여 줍니다(ELF 필요; `examples/rp2040_zero`, `examples/uno_r4_minima`의 `crash_now(1)`로 시험). 이때 CREPE가 코어의 weak 하드 폴트 핸들러(`isr_hardfault`, `HardFault_Handler`)를 정의하며, `-DCREPE_NO_CRASH_DUMP`로 끕니다. ELF가 있으면 셸에서 펌웨어의 enum 상수를 이름으로 쓸 수 있습니다(`mode = MODE_ON`; 네임스페이스·클래스 안 enum의 상수도 범위 없이 이름만으로 쓰며, 두 enum에서 값이 다른 이름은 거부).

**레지스터를 이름으로**: 칩의 SVD 파일(제조사의 레지스터 설명)이 있으면 셸에서 주변장치 레지스터를 읽고 씁니다. `%reg`는 주변장치 목록, `%reg GPIOA`는 그 레지스터들, `%reg GPIOA.ODR`은 레지스터와 필드, `%reg GPIOA.ODR.ODR5 = 1`은 필드 하나만 바꿈(읽고 고쳐 다시 씀; 1을 쓰면 지워지는 플래그는 0으로 다시 씀), `%reg GPIOA.MODER.MODER5 = Output`처럼 필드의 값 이름도 쓰며, SVD 없이 `%reg 0x40020014/16`도 됩니다. 읽기만 해도 바뀌는 레지스터(FIFO, 읽으면 지워지는 플래그)는 `!`를 붙일 때만 읽습니다(`%reg USART1.DR!`). 확장의 **레지스터** 보기는 펌웨어가 도는 동안 레지스터·주변장치·필드를 이름으로 지켜보고(셸 줄마다, 보기가 보이는 동안 `crepe.boardVarsInterval` ms마다 읽음), 클릭으로 레지스터나 필드를 바꿉니다. VS Code의 F5는 PlatformIO 보드의 SVD(STM32, RP2040, UNO R4)를, 없으면 프로젝트 폴더의 `.svd` 파일 하나나 `crepe.svd` 설정을 셸에 넘기며, `%svd 파일`로 직접 읽을 수도 있습니다. 보드는 칩의 주변장치 주소 범위만 허용합니다(`CREPE_REG_RANGES`). Cortex-M3/M4/M7/M33에서는 응답하는 장치가 없는 주소에 버스 오류를 알리고, Cortex-M0+와 ESP32 계열에서는 보드가 재시작합니다. 읽기 보호는 SVD 파일만큼만 정확합니다. STM32 것을 비롯해 많은 파일이 읽으면 플래그가 지워지거나 FIFO에서 바이트를 꺼내는 레지스터를 표시하지 않으므로, 읽을 수 있는 레지스터를 모두 읽는 `%reg 주변장치`가 플래그를 지울 수 있고 레지스터 보기는 새로 고칠 때마다 그렇게 하며, CREPE가 쓰는 UART·USB도 이 범위 안에 있습니다. AVR은 `-DCREPE_REG=1`일 때만 켜집니다.

**ESP-IDF**(`idf.py`, 5.3 이상): `runtime/`을 프로젝트의 `components/crepe/`에 복사하고, `main/CMakeLists.txt`에 `REQUIRES crepe`(요구 목록이 있으면)와 `idf_component_register` 뒤의 `crepe_bind()`를 넣고, `app_main()`에서 `crepe_start(115200)`을 부릅니다. 예제: `examples/esp_idf`. ESP32 계열(ESP-IDF와 Arduino-ESP32)에서는 크래시 때 ESP-IDF가 플래시에 남긴 코어 덤프를 읽어, 다음 연결 때 셸이 멈춘 곳과 이유를 보여 주고(ELF 필요) 지웁니다. Arduino-ESP32는 기본으로 켜져 있고, ESP-IDF 프로젝트는 `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`와 coredump 파티션이 필요합니다(예제의 `sdkconfig.defaults`, `partitions.csv`). `-DCREPE_NO_CRASH_DUMP`로 끕니다. 두 ESP32 예제의 `crash_now(1)`로 시험해 볼 수 있습니다.

ESP-IDF와 Zephyr에서는 `crepe_bind()`가 CMake 구성 때 `src/rpc_table.c`와 `src/rpc_table_cpp.cpp`를 자리 파일로 만들고, 빌드 중에 crepe bind가 내용을 채웁니다. 두 파일은 `src/`에 그대로 두세요.

**Zephyr**(4.x, `west build`): `runtime/`을 애플리케이션의 `crepe/`에 복사하고 `find_package(Zephyr)` 앞에 `list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/crepe)`를 넣습니다. `target_sources(app ...)` 뒤에 `crepe_bind(app)`, `prj.conf`에 `CONFIG_CREPE=y`(CREPE가 콘솔 UART를 쓰면 콘솔은 끔), `main()`에서 `crepe_start(115200)`. 연결은 devicetree의 `chosen crepe,uart`, 없으면 `zephyr,console`입니다. 예제: `examples/zephyr`(ESP32 계열; USB CDC ACM의 RP2040과 Arduino UNO R4 Minima — R4는 hal_renesas 모듈이 필요하고 DFU 부트로더로 dfu-util을 써서 올림, `build/<보드>/zephyr/crepe_dfu.bin`). VS Code에서는 **CREPE: Add CREPE to This Project**가 이 변경을 해 주고, F5가 `west`로 빌드해 올린 뒤 연결합니다. Cortex-M과 ESP32 계열(ESP32·ESP32-C3·ESP32-S3에서 빌드 확인, 다른 Espressif 칩은 미확인; ESP32-C3에서는 Zephyr가 MCUboot 없이는 메모리 보호를 켜지 않아 NULL 읽기·쓰기가 폴트를 내지 않고 기록도 남지 않음: `examples/zephyr/socs/esp32c3.conf`처럼 `CONFIG_BOOTLOADER_REGION_PROTECTION_ENABLE=y`를 설정하며 **이 프로젝트에 CREPE 추가**가 `socs/esp32c3.conf`에 넣어 줌, `CONFIG_RISCV_PMP`와 함께 쓰지 않음)에서는 폴트가 남긴 멈춤 기록을 다음 연결 때 셸이 보여 줍니다(ELF 필요). 이때 CREPE가 `k_sys_fatal_error_handler()`를 정의하므로, 애플리케이션이 직접 정의했다면 `CONFIG_CREPE_CRASH_DUMP=n`으로 끕니다(끄지 않으면 CREPE를 업데이트한 뒤 링크가 실패).

**그 밖의 프레임워크나 프레임워크 없음**(pico-sdk, 베어메탈): `runtime/templates/crepe_port.c`를 `src/`에 복사하고 네 함수를 보드의 시리얼 코드로 채웁니다(바이트 받기, 바이트 보내기, 프레임 끝, 마이크로초 카운터). 그다음 `crepe_init()`을 한 번, `crepe_poll()`을 자주 부릅니다. 나머지 설명은 틀 안에 있습니다.

### 라이선스

Mozilla Public License 2.0(`LICENSE`). 런타임은 펌웨어에 함께 컴파일되며, 그 펌웨어는 비공개를 포함해 어떤 라이선스로든 배포할 수 있습니다. SDK 파일 자체를 고쳐 배포하면(소스로든 펌웨어 안에든) 고친 파일을 MPL-2.0으로 공개해야 합니다. VS Code 확장과 `crepe` 프로그램은 각자의 라이선스로 무료로 쓸 수 있습니다.
