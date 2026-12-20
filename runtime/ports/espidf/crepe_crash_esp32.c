/* crepe_crash_esp32.c - the crash report on the ESP32 chips (debugger stage 2).
 *
 * ESP-IDF's panic handler writes a core dump to the flash's coredump
 * partition (Arduino-ESP32 has it on; ESP-IDF projects turn on
 * CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH).  At start the runtime copies its
 * summary to crepe_dump in RAM, the same record the Zephyr port writes
 * (core/src/crash.rs): the shell, given the ELF, reads it by name with
 * MEM_READ, shows it and clears the magic; the next crepe_poll() then
 * erases the dump in flash, so it is shown once.
 *
 *   reason  2 << 16 | EXCCAUSE (Xtensa: ESP32, S3) or 3 << 16 | mcause (RISC-V: C3)
 *   regs    a0-a12 (RISC-V: a0-a7), sp, return address, pc, 0
 *   fault   EXCVADDR / mtval, backtrace corrupted (Xtensa), 0, 0
 *   stack   Xtensa: the backtrace's PCs (past pc: return address - 3, in
 *           the call); RISC-V: the words on the stack from sp that point
 *           into code (the 1 KB dump does not fit, review #22 L5)
 */
#include "crepe.h"

#if CREPE_ENABLED && defined(CREPE_CRASH_ESP32)
#include <stdlib.h>
#include <string.h>
#include "esp_core_dump.h"
#include "esp_app_desc.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "esp_attr.h"

#define CREPE_DUMP_MAGIC 0x31445243u /* "CRD1" */
#define CREPE_DUMP_STACK 64
struct crepe_dump {
    uint32_t magic;
    uint32_t size;
    uint32_t build_id;
    uint32_t reason;
    uint32_t regs[17];
    uint32_t fault[4];
    uint32_t stack_len;
    uint32_t stack[CREPE_DUMP_STACK];
    uint32_t crc;
};
struct crepe_dump crepe_dump;
extern const volatile uint32_t crepe_build_id;
static uint8_t loaded; /* a report from flash is in crepe_dump */

/* The network key's HMAC was running (crepe_net.c, docs/protocol.md 12.1):
 * kept over the panic's restart (RTC memory not cleared at a software
 * reset), so a crash then leaves the registers, which may hold keyed hash
 * state, out of the report.  Read once at start. */
#define CRYPTO_MARK 0x4B455931u /* "KEY1" */
static RTC_NOINIT_ATTR uint32_t crypto_mark;
static int crypto_depth;
static uint8_t crypto_seen, crypto_was;

void crepe_esp_crypto(int on)
{
    if (on) {
        if (__atomic_fetch_add(&crypto_depth, 1, __ATOMIC_ACQ_REL) == 0)
            crypto_mark = CRYPTO_MARK;
    } else if (__atomic_sub_fetch(&crypto_depth, 1, __ATOMIC_ACQ_REL) == 0) {
        crypto_mark = 0;
    }
}

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void crepe_esp_crash_load(void)
{
    struct crepe_dump *d = &crepe_dump;
    esp_core_dump_summary_t *s;
    char elf[sizeof s->app_elf_sha256 + 1];
    uint32_t i;
    if (!crypto_seen) {
        crypto_seen = 1;
        crypto_was = crypto_mark == CRYPTO_MARK;
        crypto_mark = 0;
    }
    if (loaded || esp_core_dump_image_check() != ESP_OK)
        return;
    s = (esp_core_dump_summary_t *)calloc(1, sizeof *s); /* 1 KB on RISC-V */
    if (!s)
        return;
    if (esp_core_dump_get_summary(s) != ESP_OK) {
        free(s);
        return;
    }
    memset(d, 0, sizeof *d);
    d->size = sizeof *d;
    /* the crashed firmware is this one when the ELF hashes match; else 0
     * (the shell then says it is another build's report) */
    memset(elf, 0, sizeof elf);
    esp_app_get_elf_sha256(elf, sizeof elf);
    d->build_id = strncmp(elf, (const char *)s->app_elf_sha256, sizeof s->app_elf_sha256 - 1) == 0 ? crepe_build_id : 0;
#if defined(__XTENSA__)
    /* IDF gives the pc as a backtrace entry, minus 3 (review #22 M1); an
     * exception pc has no window bits, so + 3 is the pc */
    d->regs[15] = s->exc_pc + 3u;
    d->reason = (2u << 16) | (s->ex_info.exc_cause & 0xFFFFu);
    for (i = 0; i < 13; i++)
        d->regs[i] = s->ex_info.exc_a[i];
    d->regs[13] = s->ex_info.exc_a[1];
    /* a0: the caller's return address, with the window bits on top */
    d->regs[14] = s->ex_info.exc_a[0] ? ((s->ex_info.exc_a[0] & 0x3FFFFFFFu) | 0x40000000u) : 0;
    d->fault[0] = s->ex_info.exc_cause;
    d->fault[1] = s->ex_info.exc_vaddr;
    d->fault[2] = s->exc_bt_info.corrupted;
    /* bt[0] is pc */
    for (i = 1; i < s->exc_bt_info.depth && i <= CREPE_DUMP_STACK; i++)
        d->stack[i - 1] = s->exc_bt_info.bt[i];
    d->stack_len = i > 0 ? i - 1 : 0;
#else
    d->regs[15] = s->exc_pc; /* mepc */
    d->reason = (3u << 16) | (s->ex_info.mcause & 0xFFFFu);
    for (i = 0; i < 8; i++)
        d->regs[i] = s->ex_info.exc_a[i];
    d->regs[13] = s->ex_info.sp;
    d->regs[14] = s->ex_info.ra;
    d->regs[16] = s->ex_info.mstatus;
    d->fault[0] = s->ex_info.mcause;
    d->fault[1] = s->ex_info.mtval;
    {
        uint32_t n = 0, w;
        for (i = 0; i < s->exc_bt_info.dump_size / 4u && n < CREPE_DUMP_STACK; i++) {
            memcpy(&w, &s->exc_bt_info.stackdump[i * 4u], 4);
            /* return addresses: in the code (flash or IRAM), even */
            if ((w & 1u) == 0 && ((w >= SOC_IROM_LOW && w < SOC_IROM_HIGH) || (w >= SOC_IRAM_LOW && w < SOC_IRAM_HIGH)))
                d->stack[n++] = w;
        }
        d->stack_len = n;
    }
#endif
    free(s);
    if (crypto_was) {
        /* the key's HMAC was running: no data registers; sp, the return
         * address and pc (places, not values) stay */
        memset(d->regs, 0, 13 * sizeof d->regs[0]);
        d->regs[16] = 0;
    }
    d->crc = crc32((const uint8_t *)&d->size, (uint32_t)((uintptr_t)&d->crc - (uintptr_t)&d->size));
    d->magic = CREPE_DUMP_MAGIC;
    loaded = 1;
}

static void erase_task(void *arg)
{
    (void)arg;
    esp_core_dump_image_erase();
    vTaskDelete(NULL);
}

void crepe_esp_crash_poll(void)
{
    /* the shell cleared the magic after showing the report: the flash copy
     * goes too, or every start would load it again.  Erasing the partition
     * (64 KB) takes a while: in a task of its own, so the shell's next
     * requests are not held up (review #22 L3); a task that cannot be made
     * leaves the dump, shown again after the next start */
    if (loaded && crepe_dump.magic != CREPE_DUMP_MAGIC) {
        loaded = 0;
        xTaskCreate(erase_task, "crepe_erase", 4096, NULL, tskIDLE_PRIORITY + 1, NULL);
    }
}
#endif
