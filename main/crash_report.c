#include "crash_report.h"

#include <dirent.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app_fs.h"
#include "board.h"
#include "boot_guard.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_private/panic_internal.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "log_capture.h"
#include "nvs.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ARCH_RISCV
#include "riscv/rvruntime-frames.h"
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
#include "xtensa/xtensa_context.h"
#endif

static const char *TAG = "crash_report";

/* Keep at most 5 crash report sets (.txt + optional .elf) on /vescfs so even
 * the 1 MB LittleFS partition on JC4880 never fills up. */
#define CRASH_MAX_FILES         5
#define CRASH_MIN_FREE_BYTES    (96u * 1024u)
#define CRASH_RTC_MAGIC         0x43525348u /* 'CRSH' */
#define CRASH_RTC_VERSION       1u
#define CRASH_STACK_WORDS       32

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t crc32;
    uint32_t valid_panic;
    int64_t  uptime_us;
    int64_t  wall_time_s;
    int32_t  core;
    uint32_t pc;
    uint32_t ra;
    uint32_t sp;
    uint32_t cause;
    uint32_t fault_addr;
    uint32_t free_heap_int;
    uint32_t min_heap_int;
    uint32_t free_psram;
    char     task_name[24];
    char     reason[48];
    char     stage[32];
    uint32_t stack_words[CRASH_STACK_WORDS];
    uint32_t stack_count;
} crash_rtc_record_t;

static RTC_NOINIT_ATTR crash_rtc_record_t s_rtc_crash;
static atomic_int s_crash_count = 0;

static uint32_t compute_rtc_crc(const crash_rtc_record_t *r)
{
    const uint8_t *body = (const uint8_t *)&r->valid_panic;
    size_t len = sizeof(*r) - offsetof(crash_rtc_record_t, valid_panic);
    return esp_rom_crc32_le(0, body, len);
}

static bool rtc_record_valid(void)
{
    if (s_rtc_crash.magic != CRASH_RTC_MAGIC ||
        s_rtc_crash.version != CRASH_RTC_VERSION ||
        s_rtc_crash.valid_panic != 1u) {
        return false;
    }
    return compute_rtc_crc(&s_rtc_crash) == s_rtc_crash.crc32;
}

static void copy_str_panic(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t i = 0;
    while (i + 1 < dst_sz && src[i] != '\0') {
        char c = src[i];
        dst[i] = (c >= 32 && c < 127) ? c : ' ';
        i++;
    }
    dst[i] = '\0';
}

/* Linker-wrapped panic handler (-Wl,--wrap=esp_panic_handler).
 * Runs in panic context with interrupts disabled: NO malloc, NO mutexes, NO
 * flash/LittleFS calls. Captures key registers, task name, stage, and top of
 * stack into RTC_NOINIT_ATTR, then chains immediately to ESP-IDF's real panic
 * handler (which prints to UART, writes the ELF coredump if the partition
 * exists, and reboots). */
extern void __real_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    /* Avoid recursive overwrite if a second fault fires inside the handler. */
    static volatile bool s_in_panic = false;
    if (!s_in_panic) {
        s_in_panic = true;

        memset(&s_rtc_crash, 0, sizeof(s_rtc_crash));
        s_rtc_crash.version = CRASH_RTC_VERSION;
        s_rtc_crash.valid_panic = 1u;
        s_rtc_crash.uptime_us = esp_timer_get_time();

        time_t now = time(NULL);
        s_rtc_crash.wall_time_s = (now > 1700000000) ? (int64_t)now : 0;

        copy_str_panic(s_rtc_crash.stage, sizeof(s_rtc_crash.stage),
                       boot_guard_current_stage());

        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            const char *tname = pcTaskGetName(NULL);
            copy_str_panic(s_rtc_crash.task_name, sizeof(s_rtc_crash.task_name), tname);
        }

        if (info) {
            s_rtc_crash.core = info->core;
            copy_str_panic(s_rtc_crash.reason, sizeof(s_rtc_crash.reason),
                           info->reason ? info->reason : info->description);

            if (info->frame) {
#if CONFIG_IDF_TARGET_ARCH_RISCV
                const RvExcFrame *f = (const RvExcFrame *)info->frame;
                s_rtc_crash.pc         = f->mepc;
                s_rtc_crash.ra         = f->ra;
                s_rtc_crash.sp         = f->sp;
                s_rtc_crash.cause      = f->mcause;
                s_rtc_crash.fault_addr = f->mtval;
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
                const XtExcFrame *f = (const XtExcFrame *)info->frame;
                s_rtc_crash.pc         = f->pc;
                s_rtc_crash.ra         = f->a0;
                s_rtc_crash.sp         = f->a1;
                s_rtc_crash.cause      = f->exccause;
                s_rtc_crash.fault_addr = f->excvaddr;
#endif
            }
        }

        if (s_rtc_crash.sp != 0 && (s_rtc_crash.sp & 3u) == 0 &&
            esp_ptr_in_dram((const void *)(uintptr_t)s_rtc_crash.sp)) {
            const uint32_t *sp_ptr = (const uint32_t *)(uintptr_t)s_rtc_crash.sp;
            uint32_t n = 0;
            while (n < CRASH_STACK_WORDS &&
                   esp_ptr_in_dram((const void *)(sp_ptr + n))) {
                s_rtc_crash.stack_words[n] = sp_ptr[n];
                n++;
            }
            s_rtc_crash.stack_count = n;
        }

        s_rtc_crash.crc32 = compute_rtc_crc(&s_rtc_crash);
        s_rtc_crash.magic = CRASH_RTC_MAGIC;
    }

    __real_esp_panic_handler(info);
}

static const char *reset_reason_short(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:    return "poweron";
    case ESP_RST_SW:         return "sw";
    case ESP_RST_PANIC:      return "panic";
    case ESP_RST_INT_WDT:    return "int_wdt";
    case ESP_RST_TASK_WDT:   return "task_wdt";
    case ESP_RST_WDT:        return "wdt";
    case ESP_RST_CPU_LOCKUP: return "lockup";
    case ESP_RST_BROWNOUT:   return "brownout";
    case ESP_RST_EXT:        return "ext";
    case ESP_RST_DEEPSLEEP:  return "deepsleep";
    default:                 return "other";
    }
}

static bool is_abnormal_reset(esp_reset_reason_t r)
{
    return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT ||
           r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
           r == ESP_RST_CPU_LOCKUP || r == ESP_RST_BROWNOUT;
}

static bool has_suffix(const char *name, const char *suf)
{
    size_t n = strlen(name), s = strlen(suf);
    return n >= s && strcmp(name + n - s, suf) == 0;
}

static int count_txt_reports(char *oldest_name, size_t oldest_sz)
{
    if (oldest_name && oldest_sz) oldest_name[0] = '\0';
    DIR *d = opendir(CRASH_REPORT_DIR);
    if (!d) return 0;

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!has_suffix(ent->d_name, ".txt")) continue;
        count++;
        if (oldest_name && oldest_sz &&
            (oldest_name[0] == '\0' || strcmp(ent->d_name, oldest_name) < 0)) {
            strlcpy(oldest_name, ent->d_name, oldest_sz);
        }
    }
    closedir(d);
    return count;
}

static void delete_report_pair(const char *txt_name)
{
    if (!txt_name || !txt_name[0]) return;
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", CRASH_REPORT_DIR, txt_name);
    unlink(path);

    /* Remove matching .elf coredump if present. */
    size_t n = strlen(txt_name);
    if (n > 4 && strcmp(txt_name + n - 4, ".txt") == 0) {
        char elf_name[128];
        size_t stem = n - 4;
        if (stem + 5 <= sizeof(elf_name)) {
            memcpy(elf_name, txt_name, stem);
            memcpy(elf_name + stem, ".elf", 5);
            snprintf(path, sizeof(path), "%s/%s", CRASH_REPORT_DIR, elf_name);
            unlink(path);
        }
    }
}

static void rotate_reports(void)
{
    for (int guard = 0; guard < 16; guard++) {
        char oldest[128] = "";
        int cnt = count_txt_reports(oldest, sizeof(oldest));
        size_t total = 0, used = 0;
        bool low_space = false;
        if (esp_littlefs_info("storage", &total, &used) == ESP_OK && total >= used) {
            low_space = (total - used) < CRASH_MIN_FREE_BYTES;
        }
        if ((cnt < CRASH_MAX_FILES && !low_space) || oldest[0] == '\0') {
            break;
        }
        ESP_LOGW(TAG, "rotating old crash report: %s (cnt=%d low_space=%d)",
                 oldest, cnt, low_space);
        delete_report_pair(oldest);
    }
}

static uint32_t next_crash_seq(void)
{
    uint32_t seq = 0;
    nvs_handle_t h;
    if (nvs_open("crash_report", NVS_READWRITE, &h) == ESP_OK) {
        nvs_get_u32(h, "seq", &seq);
        seq++;
        nvs_set_u32(h, "seq", seq);
        nvs_commit(h);
        nvs_close(h);
    } else {
        seq = 1;
    }
    return seq;
}

static bool save_coredump_elf(const char *elf_path, size_t *out_size)
{
    if (out_size) *out_size = 0;
    size_t cd_addr = 0, cd_size = 0;
    if (esp_core_dump_image_get(&cd_addr, &cd_size) != ESP_OK || cd_size == 0) {
        return false;
    }

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!part || cd_addr < part->address ||
        (cd_addr - part->address) + cd_size > part->size) {
        ESP_LOGW(TAG, "coredump partition mismatch (addr=0x%x size=%u)",
                 (unsigned)cd_addr, (unsigned)cd_size);
        return false;
    }

    /* Check free space before copying a potentially 64 KB ELF. */
    size_t total = 0, used = 0;
    if (esp_littlefs_info("storage", &total, &used) == ESP_OK &&
        total >= used && (total - used) < cd_size + 8192u) {
        ESP_LOGW(TAG, "not enough LittleFS space for %u B coredump ELF",
                 (unsigned)cd_size);
        return false;
    }

    uint8_t *buf = malloc(4096);
    if (!buf) return false;

    FILE *f = fopen(elf_path, "wb");
    if (!f) {
        free(buf);
        return false;
    }

    size_t rel = cd_addr - part->address;
    size_t left = cd_size;
    bool ok = true;
    while (left > 0) {
        size_t chunk = left > 4096 ? 4096 : left;
        if (esp_partition_read(part, rel, buf, chunk) != ESP_OK ||
            fwrite(buf, 1, chunk, f) != chunk) {
            ok = false;
            break;
        }
        rel += chunk;
        left -= chunk;
    }
    fclose(f);
    free(buf);

    if (!ok) {
        unlink(elf_path);
        return false;
    }
    if (out_size) *out_size = cd_size;
    return true;
}

void crash_report_refresh_count(void)
{
    if (!app_fs_ready()) return;
    atomic_store(&s_crash_count, count_txt_reports(NULL, 0));
}

int crash_report_count(void)
{
    return atomic_load(&s_crash_count);
}

void crash_report_boot_check(void)
{
    const esp_reset_reason_t rr = esp_reset_reason();
    const bool abnormal = is_abnormal_reset(rr);
    const bool has_rtc = rtc_record_valid();
    const bool has_cd = (esp_core_dump_image_check() == ESP_OK);

    /* Snapshot RTC record to local stack and disarm immediately so a crash
     * while saving never loops forever on the same record. */
    crash_rtc_record_t rtc = s_rtc_crash;
    s_rtc_crash.magic = 0;

    if (!app_fs_wait_ready(3000)) {
        ESP_LOGW(TAG, "LittleFS not ready — skipping crash check");
        log_capture_free_prev_boot();
        return;
    }

    if (!abnormal && !has_rtc && !has_cd) {
        log_capture_free_prev_boot();
        crash_report_refresh_count();
        return;
    }

    mkdir(CRASH_REPORT_DIR, 0755);
    rotate_reports();

    /* Build chronological filename stem. */
    char stem[96];
    time_t ts = (has_rtc && rtc.wall_time_s > 1700000000)
                    ? (time_t)rtc.wall_time_s
                    : time(NULL);
    const char *rname = reset_reason_short(rr);
    if (ts > 1700000000) {
        struct tm tm_utc;
        gmtime_r(&ts, &tm_utc);
        snprintf(stem, sizeof(stem), "crash-%04d%02d%02d-%02d%02d%02d-%s",
                 tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                 tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec, rname);
    } else {
        uint32_t seq = next_crash_seq();
        snprintf(stem, sizeof(stem), "crash-%04lu-%s", (unsigned long)seq, rname);
    }

    char txt_path[160], elf_path[160];
    snprintf(txt_path, sizeof(txt_path), "%s/%s.txt", CRASH_REPORT_DIR, stem);
    snprintf(elf_path, sizeof(elf_path), "%s/%s.elf", CRASH_REPORT_DIR, stem);

    /* Save ELF coredump first (if present) so the .txt can reference it. */
    bool saved_elf = false;
    size_t elf_size = 0;
    esp_core_dump_summary_t *summary = NULL;
    if (has_cd) {
        summary = calloc(1, sizeof(*summary));
        if (summary && esp_core_dump_get_summary(summary) != ESP_OK) {
            free(summary);
            summary = NULL;
        }
        saved_elf = save_coredump_elf(elf_path, &elf_size);
        esp_core_dump_image_erase();
    }

    FILE *f = fopen(txt_path, "wb");
    if (f) {
        const esp_app_desc_t *app = esp_app_get_description();
        const esp_partition_t *slot = esp_ota_get_running_partition();
        char sha_hex[65] = "";
        if (app) {
            for (int i = 0; i < 32; i++) {
                snprintf(sha_hex + i * 2, 3, "%02x", app->app_elf_sha256[i]);
            }
        }

        fprintf(f, "=== CRASH REPORT ===\n");
        fprintf(f, "fw: %s (%s)\n", app ? app->version : "?", BOARD_MODEL_NAME);
        fprintf(f, "elf_sha256: %s\n", sha_hex);
        fprintf(f, "slot: %s\n", slot ? slot->label : "?");
        fprintf(f, "reset_reason: %s (%d)\n", rname, (int)rr);
        if (ts > 1700000000) {
            struct tm tm_utc;
            gmtime_r(&ts, &tm_utc);
            fprintf(f, "when_utc: %04d-%02d-%02d %02d:%02d:%02d\n",
                    tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                    tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
        }
        if (has_rtc) {
            unsigned long s = (unsigned long)(rtc.uptime_us / 1000000LL);
            fprintf(f, "uptime: %02lu:%02lu:%02lu (%lld ms)\n",
                    s / 3600, (s % 3600) / 60, s % 60,
                    (long long)(rtc.uptime_us / 1000LL));
            fprintf(f, "boot_guard_stage: %s\n", rtc.stage[0] ? rtc.stage : "?");
        }
        fprintf(f, "recovery_mode: %s\n", boot_guard_recovery() ? "true" : "false");
        if (saved_elf) {
            fprintf(f, "coredump_elf: %s.elf (%u bytes)\n", stem, (unsigned)elf_size);
        } else {
            fprintf(f, "coredump_elf: none\n");
        }

        if (has_rtc) {
            fprintf(f, "\n--- PANIC (RTC) ---\n");
            fprintf(f, "core: %ld\n", (long)rtc.core);
            fprintf(f, "task: %s\n", rtc.task_name[0] ? rtc.task_name : "?");
            if (rtc.reason[0]) fprintf(f, "reason: %s\n", rtc.reason);
#if CONFIG_IDF_TARGET_ARCH_RISCV
            fprintf(f, "mepc: 0x%08lx  ra: 0x%08lx  sp: 0x%08lx\n",
                    (unsigned long)rtc.pc, (unsigned long)rtc.ra, (unsigned long)rtc.sp);
            fprintf(f, "mcause: 0x%08lx  mtval: 0x%08lx\n",
                    (unsigned long)rtc.cause, (unsigned long)rtc.fault_addr);
#else
            fprintf(f, "pc: 0x%08lx  a0: 0x%08lx  a1: 0x%08lx\n",
                    (unsigned long)rtc.pc, (unsigned long)rtc.ra, (unsigned long)rtc.sp);
            fprintf(f, "exccause: 0x%08lx  excvaddr: 0x%08lx\n",
                    (unsigned long)rtc.cause, (unsigned long)rtc.fault_addr);
#endif
            if (rtc.stack_count > 0) {
                fprintf(f, "stack:");
                for (uint32_t i = 0; i < rtc.stack_count; i++) {
                    fprintf(f, "%s0x%08lx", (i % 4 == 0) ? "\n  " : " ",
                            (unsigned long)rtc.stack_words[i]);
                }
                fprintf(f, "\n");
            }
        }

        if (summary) {
            fprintf(f, "\n--- COREDUMP SUMMARY ---\n");
            fprintf(f, "task: %.16s\n", summary->exc_task);
            fprintf(f, "exc_pc: 0x%08lx\n", (unsigned long)summary->exc_pc);
#if CONFIG_IDF_TARGET_ARCH_RISCV
            fprintf(f, "mcause: 0x%08lx  mtval: 0x%08lx\n",
                    (unsigned long)summary->ex_info.mcause,
                    (unsigned long)summary->ex_info.mtval);
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
            fprintf(f, "exc_cause: 0x%08lx  exc_vaddr: 0x%08lx\n",
                    (unsigned long)summary->ex_info.exc_cause,
                    (unsigned long)summary->ex_info.exc_vaddr);
#endif
        }

        size_t prev_len = 0;
        const char *prev_log = log_capture_prev_boot(&prev_len);
        if (prev_log && prev_len > 0) {
            fprintf(f, "\n--- LAST LOGS (%u bytes) ---\n", (unsigned)prev_len);
            fwrite(prev_log, 1, prev_len, f);
            if (prev_log[prev_len - 1] != '\n') fputc('\n', f);
        }

        fclose(f);
        ESP_LOGW(TAG, "saved crash report %s%s", txt_path,
                 saved_elf ? " (+ .elf)" : "");
    } else {
        ESP_LOGE(TAG, "failed to open %s (errno=%d)", txt_path, errno);
    }

    if (summary) free(summary);
    log_capture_free_prev_boot();
    crash_report_refresh_count();
}
