/*
 * rpi_trip_log.c — Persistent trip statistics logger for Linux (RPi 3A+ & TF811)
 *
 * Stores compact 32-byte binary trip records under /vescfs/trips/t_NNNNNN.bin.
 * Buffers samples in RAM and flushes every 60 s (or on trip reset / shutdown)
 * to minimize NOR JFFS2 wear on TF811 while enforcing a strict storage cap.
 */
#define _DEFAULT_SOURCE
#include "trip_log.h"
#include "rpi_tick.h"
#include "rpi_vesc.h"
#include "settings_wrapper.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TRIPS_DIR           "/vescfs/trips"
#define TRIP_REC_MAGIC      0x54524950u /* 'TRIP' */
#define SAMPLE_INTERVAL_MS  10000U
#define FLUSH_BUF_CAP       6           /* flush to flash every ~60 s */
#define MAX_TRIP_FILES      50
#ifdef TF811_PORT
#define MAX_TOTAL_BYTES     (128U * 1024U)
#else
#define MAX_TOTAL_BYTES     (512U * 1024U)
#endif

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t t_s;
    uint32_t distance_m;
    int32_t  ah_x1000;
    int32_t  wh_x100;
    int16_t  speed_dkmh;
    int16_t  power_w;
    uint16_t voltage_dv;
    int16_t  temp_motor_dc;
    int16_t  temp_fet_dc;
    uint8_t  batt_pct;
    uint8_t  flags;
} rpi_trip_rec_t;

_Static_assert(sizeof(rpi_trip_rec_t) == 32, "rpi_trip_rec_t must be 32 bytes");

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static bool            s_inited = false;
static uint32_t        s_cur_trip_id = 1;
static uint32_t        s_cur_t_s = 0;
static uint32_t        s_cur_samples = 0;
static uint32_t        s_last_tick_ms = 0;
static uint32_t        s_last_sample_ms = 0;
static int16_t         s_peak_speed_dkmh = 0;
static uint8_t         s_idle_samples = 0;
static uint32_t        s_last_dist_m = 0;

/* Cumulative Wh tracking across VESC reboots within the same trip */
static bool            s_have_last_wh = false;
static float           s_last_net_wh = 0.0f;
static double          s_cur_trip_wh = 0.0;

/* RAM write buffer for current trip */
static rpi_trip_rec_t  s_buf[FLUSH_BUF_CAP];
static int             s_buf_len = 0;

static trip_speed_provider_t s_speed_prov = NULL;

extern float rpi_trip_get_km(void);
extern float rpi_trip_get_ah(void);

static void trip_path(char *out, size_t cap, uint32_t id)
{
    snprintf(out, cap, "%s/t_%06u.bin", TRIPS_DIR, (unsigned)id);
}

static bool parse_trip_filename(const char *name, uint32_t *id_out)
{
    if (!name || strncmp(name, "t_", 2) != 0) return false;
    const char *dot = strstr(name, ".bin");
    if (!dot || dot[4] != '\0') return false;
    char *end = NULL;
    unsigned long v = strtoul(name + 2, &end, 10);
    if (end != dot || v == 0 || v > 999999UL) return false;
    if (id_out) *id_out = (uint32_t)v;
    return true;
}

static int cmp_u32_desc(const void *a, const void *b)
{
    uint32_t ua = *(const uint32_t *)a;
    uint32_t ub = *(const uint32_t *)b;
    return (ub > ua) - (ub < ua);
}

static int scan_trip_ids_locked(uint32_t *ids, int cap)
{
    DIR *d = opendir(TRIPS_DIR);
    if (!d) return 0;
    int n = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        uint32_t id = 0;
        if (!parse_trip_filename(ent->d_name, &id)) continue;
        if (n < cap) ids[n++] = id;
    }
    closedir(d);
    if (n > 1) qsort(ids, (size_t)n, sizeof(uint32_t), cmp_u32_desc);
    return n;
}

static void prune_old_trips_locked(void)
{
    uint32_t ids[128];
    int n = scan_trip_ids_locked(ids, 128);
    if (n <= 1) return;

    size_t total = 0;
    size_t sizes[128];
    for (int i = 0; i < n; i++) {
        char path[64];
        struct stat st;
        trip_path(path, sizeof path, ids[i]);
        sizes[i] = (stat(path, &st) == 0 && st.st_size > 0) ? (size_t)st.st_size : 0;
        total += sizes[i];
    }

    /* Delete oldest files (tail of descending list), never deleting current trip */
    for (int i = n - 1; i >= 0; i--) {
        if (i < MAX_TRIP_FILES && total <= MAX_TOTAL_BYTES) break;
        if (ids[i] == s_cur_trip_id) continue;
        char path[64];
        trip_path(path, sizeof path, ids[i]);
        if (unlink(path) == 0) {
            total -= sizes[i];
        }
    }
}

static void flush_locked(void)
{
    if (s_buf_len <= 0) return;
    mkdir("/vescfs", 0755);
    mkdir(TRIPS_DIR, 0755);
    char path[64];
    trip_path(path, sizeof path, s_cur_trip_id);
    FILE *f = fopen(path, "ab");
    if (f) {
        fwrite(s_buf, sizeof(rpi_trip_rec_t), (size_t)s_buf_len, f);
        fflush(f);
        fclose(f);
    }
    s_buf_len = 0;
    prune_old_trips_locked();
}

void trip_log_init(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_inited) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    mkdir("/vescfs", 0755);
    mkdir(TRIPS_DIR, 0755);

    uint32_t ids[128];
    int n = scan_trip_ids_locked(ids, 128);
    if (n > 0) {
        s_cur_trip_id = ids[0];
        char path[64];
        trip_path(path, sizeof path, s_cur_trip_id);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            if (sz >= (long)sizeof(rpi_trip_rec_t)) {
                s_cur_samples = (uint32_t)(sz / (long)sizeof(rpi_trip_rec_t));
                fseek(f, (long)(s_cur_samples - 1U) * (long)sizeof(rpi_trip_rec_t), SEEK_SET);
                rpi_trip_rec_t last;
                if (fread(&last, sizeof last, 1, f) == 1 && last.magic == TRIP_REC_MAGIC) {
                    s_cur_t_s     = last.t_s;
                    s_last_dist_m = last.distance_m;
                    s_cur_trip_wh = (double)last.wh_x100 / 100.0;
                }
            }
            fclose(f);
        }
    } else {
        s_cur_trip_id = 1;
        s_cur_t_s = 0;
        s_cur_samples = 0;
        s_cur_trip_wh = 0.0;
    }
    s_buf_len = 0;
    s_last_tick_ms = 0;
    s_last_sample_ms = 0;
    s_peak_speed_dkmh = 0;
    s_idle_samples = 0;
    s_have_last_wh = false;
    s_inited = true;
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "rpi_trip_log: initialized (trip #%u, %u existing samples, %d trips)\n",
            (unsigned)s_cur_trip_id, (unsigned)s_cur_samples, n);
}

void trip_log_set_speed_provider(trip_speed_provider_t fn)
{
    pthread_mutex_lock(&s_lock);
    s_speed_prov = fn;
    pthread_mutex_unlock(&s_lock);
}

void trip_log_odo_flush(void) { }

void rpi_trip_log_flush(void)
{
    pthread_mutex_lock(&s_lock);
    flush_locked();
    pthread_mutex_unlock(&s_lock);
}

void trip_log_new_trip(void)
{
    pthread_mutex_lock(&s_lock);
    if (!s_inited) {
        pthread_mutex_unlock(&s_lock);
        trip_log_init();
        pthread_mutex_lock(&s_lock);
    }
    flush_locked();
    if (s_cur_samples > 0) {
        s_cur_trip_id++;
    }
    s_cur_t_s = 0;
    s_cur_samples = 0;
    s_last_dist_m = 0;
    s_cur_trip_wh = 0.0;
    s_have_last_wh = false;
    s_peak_speed_dkmh = 0;
    s_idle_samples = 0;
    s_last_sample_ms = 0;
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "rpi_trip_log: started new trip #%u\n", (unsigned)s_cur_trip_id);
}

void trip_log_delete_trip(uint32_t trip_id)
{
    pthread_mutex_lock(&s_lock);
    if (trip_id == 0 || trip_id == s_cur_trip_id) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    char path[64];
    trip_path(path, sizeof path, trip_id);
    unlink(path);
    pthread_mutex_unlock(&s_lock);
}

bool trip_log_is_trip_deleted(uint32_t trip_id)
{
    (void)trip_id;
    return false;
}

void trip_log_tick(const vesc_setup_values_t *rt)
{
    if (!rt) return;
    if (!s_inited) trip_log_init();

    uint32_t now = rpi_tick_ms();
    float spd_kmh = fabsf(rt->speed * 3.6f);
    if (s_speed_prov) {
        float ext = 0.0f;
        if (s_speed_prov(&ext) == TRIP_SPEED_PROV_FRESH) spd_kmh = fabsf(ext);
    }
    int16_t spd_dkmh = (int16_t)llround(spd_kmh * 10.0);
    if (spd_dkmh < 0) spd_dkmh = 0;

    pthread_mutex_lock(&s_lock);
    if (spd_dkmh > s_peak_speed_dkmh) s_peak_speed_dkmh = spd_dkmh;

    /* Track net Wh delta safely across VESC reboots */
    float net_wh = rt->watt_hours - rt->watt_hours_charged;
    if (isfinite(net_wh)) {
        if (s_have_last_wh) {
            float dwh = net_wh - s_last_net_wh;
            if (dwh > -50.0f && dwh < 200.0f) {
                s_cur_trip_wh += (double)dwh;
                if (s_cur_trip_wh < 0.0) s_cur_trip_wh = 0.0;
            }
        }
        s_last_net_wh = net_wh;
        s_have_last_wh = true;
    }

    if (s_last_tick_ms == 0) {
        s_last_tick_ms = now;
    } else {
        uint32_t dt_ms = now - s_last_tick_ms;
        if (dt_ms >= 1000U) {
            if (dt_ms <= 15000U) {
                s_cur_t_s += dt_ms / 1000U;
            }
            s_last_tick_ms = now - (dt_ms % 1000U);
        }
    }

    bool first = (s_cur_samples == 0);
    if (!first && (now - s_last_sample_ms) < SAMPLE_INTERVAL_MS) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    s_last_sample_ms = now;

    uint32_t dist_m = (uint32_t)llround((double)rpi_trip_get_km() * 1000.0);
    double pwr = (double)rt->v_in * (double)rt->current_in;
    bool active = first || (s_peak_speed_dkmh >= 5) || (fabs(pwr) >= 15.0) || (dist_m != s_last_dist_m);
    if (!active) {
        if (s_idle_samples >= 2) {
            s_peak_speed_dkmh = 0;
            pthread_mutex_unlock(&s_lock);
            return;
        }
        s_idle_samples++;
    } else {
        s_idle_samples = 0;
    }

    rpi_trip_rec_t rec;
    memset(&rec, 0, sizeof rec);
    rec.magic         = TRIP_REC_MAGIC;
    rec.t_s           = s_cur_t_s;
    rec.distance_m    = dist_m;
    rec.ah_x1000      = (int32_t)llround((double)rpi_trip_get_ah() * 1000.0);
    rec.wh_x100       = (int32_t)llround(s_cur_trip_wh * 100.0);
    rec.speed_dkmh    = s_peak_speed_dkmh;
    if (pwr > 32000.0) pwr = 32000.0;
    if (pwr < -32000.0) pwr = -32000.0;
    rec.power_w       = (int16_t)llround(pwr);
    double vdv        = (double)rt->v_in * 10.0;
    rec.voltage_dv    = (vdv > 0.0 && vdv < 65000.0) ? (uint16_t)llround(vdv) : 0;
    rec.temp_motor_dc = (int16_t)llround((double)rt->temp_motor * 10.0);
    rec.temp_fet_dc   = (int16_t)llround((double)rt->temp_mos * 10.0);
    double bp         = (double)rt->battery_level * 100.0;
    if (bp < 0.0) bp = 0.0;
    if (bp > 100.0) bp = 100.0;
    rec.batt_pct      = (uint8_t)llround(bp);

    s_buf[s_buf_len++] = rec;
    s_cur_samples++;
    s_last_dist_m = dist_m;
    s_peak_speed_dkmh = 0;

    if (s_buf_len >= FLUSH_BUF_CAP || first) {
        flush_locked();
    }
    pthread_mutex_unlock(&s_lock);
}

static void fold_rec_into_summary(trip_summary_t *s, const rpi_trip_rec_t *r)
{
    if (r->magic != TRIP_REC_MAGIC) return;
    if (r->t_s > s->duration_s) s->duration_s = r->t_s;
    if (r->distance_m > s->distance_m) s->distance_m = r->distance_m;
    float ah = (float)r->ah_x1000 / 1000.0f;
    float wh = (float)r->wh_x100 / 100.0f;
    if (ah > s->ah) s->ah = ah;
    if (wh > s->wh) s->wh = wh;
    if (r->speed_dkmh > (int16_t)s->max_speed_dkmh) {
        s->max_speed_dkmh = (uint16_t)r->speed_dkmh;
    }
    if (r->voltage_dv > 0 && (s->min_voltage_dv == 0 || r->voltage_dv < s->min_voltage_dv)) {
        s->min_voltage_dv = r->voltage_dv;
    }
    s->sample_count++;
}

int trip_log_list_trips(trip_summary_t *out, int max)
{
    if (!out || max <= 0) return 0;
    if (!s_inited) trip_log_init();

    pthread_mutex_lock(&s_lock);
    uint32_t ids[128];
    int n = scan_trip_ids_locked(ids, 128);

    /* Include current trip even if still only in RAM buffer */
    bool have_cur = false;
    for (int i = 0; i < n; i++) {
        if (ids[i] == s_cur_trip_id) { have_cur = true; break; }
    }
    if (!have_cur && s_buf_len > 0 && n < 128) {
        memmove(&ids[1], &ids[0], (size_t)n * sizeof(uint32_t));
        ids[0] = s_cur_trip_id;
        n++;
    }

    int written = 0;
    for (int i = 0; i < n && written < max; i++) {
        trip_summary_t s;
        memset(&s, 0, sizeof s);
        s.trip_id = ids[i];
        s.is_current = (ids[i] == s_cur_trip_id);

        char path[64];
        trip_path(path, sizeof path, ids[i]);
        FILE *f = fopen(path, "rb");
        if (f) {
            rpi_trip_rec_t rec;
            while (fread(&rec, sizeof rec, 1, f) == 1) {
                fold_rec_into_summary(&s, &rec);
            }
            fclose(f);
        }
        if (s.is_current) {
            for (int j = 0; j < s_buf_len; j++) {
                fold_rec_into_summary(&s, &s_buf[j]);
            }
        }
        if (s.sample_count == 0) continue;
        if (s.duration_s > 0 && s.distance_m > 0) {
            double avg = ((double)s.distance_m / 1000.0) / ((double)s.duration_s / 3600.0);
            if (avg > 6000.0) avg = 6000.0;
            s.avg_speed_dkmh = (uint16_t)llround(avg * 10.0);
        }
        out[written++] = s;
    }
    pthread_mutex_unlock(&s_lock);
    return written;
}

int trip_log_read_series(uint32_t trip_id, trip_sample_t *out, int max)
{
    if (!out || max <= 0 || trip_id == 0) return 0;
    if (!s_inited) trip_log_init();

    pthread_mutex_lock(&s_lock);
    char path[64];
    trip_path(path, sizeof path, trip_id);
    size_t file_cnt = 0;
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 0) {
        file_cnt = (size_t)st.st_size / sizeof(rpi_trip_rec_t);
    }
    size_t ram_cnt = (trip_id == s_cur_trip_id) ? (size_t)s_buf_len : 0;
    size_t total = file_cnt + ram_cnt;
    if (total == 0) {
        pthread_mutex_unlock(&s_lock);
        return 0;
    }

    rpi_trip_rec_t *all = malloc(total * sizeof(rpi_trip_rec_t));
    if (!all) {
        pthread_mutex_unlock(&s_lock);
        return 0;
    }
    size_t valid = 0;
    if (file_cnt > 0) {
        FILE *f = fopen(path, "rb");
        if (f) {
            rpi_trip_rec_t rec;
            while (valid < file_cnt && fread(&rec, sizeof rec, 1, f) == 1) {
                if (rec.magic == TRIP_REC_MAGIC) all[valid++] = rec;
            }
            fclose(f);
        }
    }
    for (size_t j = 0; j < ram_cnt; j++) {
        if (s_buf[j].magic == TRIP_REC_MAGIC) all[valid++] = s_buf[j];
    }
    pthread_mutex_unlock(&s_lock);

    if (valid == 0) {
        free(all);
        return 0;
    }

    int out_n = (valid <= (size_t)max) ? (int)valid : max;
    for (int b = 0; b < out_n; b++) {
        size_t lo = ((size_t)b * valid) / (size_t)out_n;
        size_t hi = ((size_t)(b + 1) * valid) / (size_t)out_n;
        if (hi <= lo) hi = lo + 1;
        if (hi > valid) hi = valid;
        size_t cnt = hi - lo;

        int64_t spd = 0, pwr = 0, tm = 0, tf = 0;
        uint64_t v = 0, bp = 0;
        for (size_t i = lo; i < hi; i++) {
            spd += all[i].speed_dkmh;
            pwr += all[i].power_w;
            v   += all[i].voltage_dv;
            tm  += all[i].temp_motor_dc;
            tf  += all[i].temp_fet_dc;
            bp  += all[i].batt_pct;
        }
        out[b].t_s            = all[lo + cnt / 2].t_s;
        out[b].speed_dkmh     = (int16_t)(spd / (int64_t)cnt);
        out[b].power_w        = (int16_t)(pwr / (int64_t)cnt);
        out[b].voltage_dv     = (uint16_t)(v / cnt);
        out[b].temp_motor_dc  = (int16_t)(tm / (int64_t)cnt);
        out[b].temp_fet_dc    = (int16_t)(tf / (int64_t)cnt);
        out[b].temp_motor2_dc = 0;
        out[b].temp_fet2_dc   = 0;
        out[b].batt_pct       = (uint8_t)(bp / cnt);
    }

    free(all);
    return out_n;
}

/* Live totals helpers used by trip_statistics.c (mirrors vesc_trip_persist on ESP32) */
float trip_persist_get_trip_km(void)
{
    return rpi_trip_get_km();
}

uint32_t trip_persist_get_uptime_ms(void)
{
    pthread_mutex_lock(&s_lock);
    uint32_t ms = s_cur_t_s * 1000U;
    pthread_mutex_unlock(&s_lock);
    return ms;
}

void battery_calc_reset_trip_and_ah(void)
{
    extern void rpi_trip_reset(void);
    rpi_trip_reset();
    trip_log_new_trip();
}
