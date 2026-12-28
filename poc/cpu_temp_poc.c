/*
 * cpu_temp_poc.c - nvtop CPU temperature POC
 *
 * Minimal Linux program that periodically reads the CPU temperature from the
 * standard read-only sysfs interfaces:
 *   /sys/class/thermal/thermal_zoneN/temp
 *   /sys/class/hwmon/hwmonN/tempM_input
 *
 * Only reads files that are world-readable; performs no writes, no ioctl,
 * and requires no privileges.
 *
 * Build: gcc -O2 -Wall -Wextra -std=c11 -o cpu_temp_poc cpu_temp_poc.c
 * Usage: ./cpu_temp_poc [interval_ms=1000] [count=10]   (count 0 = forever)
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_SENSORS 256
#define SYS_THERMAL "/sys/class/thermal"
#define SYS_HWMON   "/sys/class/hwmon"

typedef struct {
    char kind[8];          /* "hwmon" or "thermal" */
    char chip[64];         /* hwmon "name" or thermal zone "type" */
    char label[96];        /* tempN_label, or chip/type when absent */
    char path[PATH_MAX];   /* temp*_input or thermal_zoneN/temp */
    int score;             /* CPU-likeness score */
} Sensor;

static Sensor g_sensors[MAX_SENSORS];
static int g_sensor_count = 0;

static void trim(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

/* Read one line of text from path; returns 0 on success. */
static int read_line(const char *path, char *buf, size_t bufsz) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, (int)bufsz, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    trim(buf);
    return 0;
}

/* Read a milli-degree Celsius integer; returns 0 on success. */
static int read_milli_c(const char *path, long *out) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    long v = 0;
    int ok = (fscanf(f, "%ld", &v) == 1);
    fclose(f);
    if (!ok) return -1;
    *out = v;
    return 0;
}

static int contains_ci(const char *haystack, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return 1;
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

/*
 * Rough CPU-likeness score based on chip/zone type and label.  Negative scores
 * mean "definitely not the CPU" (discrete GPU, NVMe, Wi-Fi, battery, ...).
 */
static int score_sensor(const char *chip, const char *label) {
    int score = 0;

    /* Chip / thermal zone type */
    if (contains_ci(chip, "amdgpu") || contains_ci(chip, "nouveau") ||
        contains_ci(chip, "nvidia") || contains_ci(chip, "radeon") ||
        contains_ci(chip, "nvme") || contains_ci(chip, "iwlwifi") ||
        contains_ci(chip, "battery")) {
        score -= 100;
    }
    if (contains_ci(chip, "coretemp") || contains_ci(chip, "k10temp") ||
        contains_ci(chip, "zenpower") || contains_ci(chip, "cpu_thermal") ||
        contains_ci(chip, "x86_pkg_temp") || contains_ci(chip, "cpu-thermal") ||
        contains_ci(chip, "soc_thermal")) {
        score += 60;
    } else if (contains_ci(chip, "acpitz")) {
        score += 20;
    }

    /* Label (tempN_label or chip name) */
    if (contains_ci(label, "package id 0") || contains_ci(label, "physical id 0") ||
        contains_ci(label, "tdie") || contains_ci(label, "tctl")) {
        score += 40;
    } else if (contains_ci(label, "cpu") || contains_ci(label, "core") ||
               contains_ci(label, "pkg")) {
        score += 20;
    }
    if (contains_ci(label, "gpu") || contains_ci(label, "nvme") ||
        contains_ci(label, "wifi")) {
        score -= 50;
    }
    return score;
}

static void add_sensor(const char *kind, const char *chip, const char *label,
                       const char *path) {
    if (g_sensor_count >= MAX_SENSORS) return;

    /* Sanity filter: a CPU temperature is in a plausible range.  Reading here
     * also proves the file is readable by the current user. */
    long milli = 0;
    if (read_milli_c(path, &milli) != 0) return;
    if (milli < -40000 || milli > 200000) return;

    Sensor *s = &g_sensors[g_sensor_count++];
    snprintf(s->kind, sizeof(s->kind), "%s", kind);
    snprintf(s->chip, sizeof(s->chip), "%s", chip);
    snprintf(s->label, sizeof(s->label), "%s", label);
    snprintf(s->path, sizeof(s->path), "%s", path);
    s->score = score_sensor(chip, label);
}

static int is_number(const char *s) {
    if (!*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
    }
    return 1;
}

static void discover_thermal(void) {
    DIR *d = opendir(SYS_THERMAL);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
        if (!is_number(de->d_name + 12)) continue;

        char dir[PATH_MAX], temp_path[PATH_MAX], type_path[PATH_MAX];
        char type[96] = "thermal";
        snprintf(dir, sizeof(dir), "%s/%s", SYS_THERMAL, de->d_name);
        snprintf(temp_path, sizeof(temp_path), "%s/temp", dir);
        snprintf(type_path, sizeof(type_path), "%s/type", dir);
        read_line(type_path, type, sizeof(type));
        add_sensor("thermal", type, type, temp_path);
    }
    closedir(d);
}

static void discover_hwmon(void) {
    DIR *d = opendir(SYS_HWMON);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
        if (!is_number(de->d_name + 5)) continue;

        char dir[PATH_MAX], name_path[PATH_MAX];
        char chip[64] = "hwmon";
        snprintf(dir, sizeof(dir), "%s/%s", SYS_HWMON, de->d_name);
        snprintf(name_path, sizeof(name_path), "%s/name", dir);
        read_line(name_path, chip, sizeof(chip));

        DIR *hd = opendir(dir);
        if (!hd) continue;
        struct dirent *he;
        while ((he = readdir(hd)) != NULL) {
            int idx = -1;
            char suffix[16] = "";
            if (sscanf(he->d_name, "temp%d_%15s", &idx, suffix) != 2) continue;
            if (strcmp(suffix, "input") != 0) continue;

            char input_path[PATH_MAX], label_path[PATH_MAX];
            char label[96];
            snprintf(input_path, sizeof(input_path), "%s/%s", dir, he->d_name);
            snprintf(label_path, sizeof(label_path), "%s/temp%d_label", dir, idx);
            if (read_line(label_path, label, sizeof(label)) != 0) {
                snprintf(label, sizeof(label), "%s", chip);
            }
            add_sensor("hwmon", chip, label, input_path);
        }
        closedir(hd);
    }
    closedir(d);
}

static int pick_cpu_sensor(void) {
    int best = 0;
    for (int i = 1; i < g_sensor_count; ++i) {
        if (g_sensors[i].score > g_sensors[best].score) best = i;
    }
    return best;
}

static void sleep_ms(long ms) {
    struct timespec req = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
        /* resume on signal */
    }
}

int main(int argc, char **argv) {
    long interval_ms = 1000;
    long count = 10;

    if (argc >= 2) interval_ms = strtol(argv[1], NULL, 10);
    if (argc >= 3) count = strtol(argv[2], NULL, 10);
    if (interval_ms < 100) interval_ms = 100;

    printf("Scanning %s and %s ...\n", SYS_THERMAL, SYS_HWMON);
    discover_thermal();
    discover_hwmon();

    if (g_sensor_count == 0) {
        fprintf(stderr,
                "No readable temperature sensor found.\n"
                "Checked: /sys/class/thermal/thermal_zone*/temp and "
                "/sys/class/hwmon/hwmon*/temp*_input\n"
                "This kernel/WSL environment may not expose any CPU thermal sensor.\n");
        return 2;
    }

    int best = pick_cpu_sensor();
    printf("Found %d sensor(s):\n", g_sensor_count);
    for (int i = 0; i < g_sensor_count; ++i) {
        const Sensor *s = &g_sensors[i];
        printf("  %c [%s] %-28s chip=%-14s label=%-22s score=%d\n",
               i == best ? '>' : ' ', s->kind, s->path, s->chip, s->label, s->score);
    }
    printf("Selected CPU sensor: [%s] %s / %s (score=%d)\n\n",
           g_sensors[best].kind, g_sensors[best].chip, g_sensors[best].label,
           g_sensors[best].score);

    const Sensor *cpu = &g_sensors[best];
    for (long i = 0; count == 0 || i < count; ++i) {
        long milli = 0;
        time_t t = time(NULL);
        struct tm tmv;
        char ts[32];
        localtime_r(&t, &tmv);
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);

        if (read_milli_c(cpu->path, &milli) == 0) {
            double celsius = (double)milli / 1000.0;
            printf("[%s] CPU %.1f \xE2\x84\x83  (%s / %s)\n",
                   ts, celsius, cpu->chip, cpu->label);
        } else {
            printf("[%s] read failed: %s (%s)\n", ts, cpu->path, strerror(errno));
        }
        fflush(stdout);
        if (count == 0 || i + 1 < count) sleep_ms(interval_ms);
    }
    return 0;
}
