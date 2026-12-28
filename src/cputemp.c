/*
 * CPU temperature source for nvtop.
 *
 * This file is part of Nvtop.
 *
 * Nvtop is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Nvtop is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with nvtop.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

// CPU temperature of the machine nvtop runs on. On Linux the standard read-only
// hwmon/thermal sysfs interfaces are used. Under WSL the guest exposes no
// sensor at all, so a file written on the host by a helper program is read
// instead. Its path can be given by NVTOP_CPU_TEMP_FILE, or baked in at build
// time through NVTOP_CPU_TEMP_FILE_DEFAULT.

#include "nvtop/cputemp.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CPU_TEMP_FILE_ENV "NVTOP_CPU_TEMP_FILE"
// Optional file path compiled in for setups without any sysfs sensor (WSL).
#ifndef NVTOP_CPU_TEMP_FILE_DEFAULT
#define NVTOP_CPU_TEMP_FILE_DEFAULT ""
#endif
// A reading written by the helper further ago than this, in seconds, is
// considered stale: the helper stopped and the last value would mislead.
#define CPU_TEMP_FILE_MAX_AGE 5.0
// Plausible bounds for a CPU temperature in degrees Celsius.
#define CPU_TEMP_MIN (-20.0)
#define CPU_TEMP_MAX (150.0)

// ------------------------------------------------------------------ WSL helper

// Under WSL the guest exposes no CPU temperature sensor. The Debian package
// ships a Windows helper (PawnIO based) that nvtop copies to the Windows side
// and starts the first time it runs; the helper writes the reading to a file
// that this process reads like any other helper file.
#ifndef NVTOP_WSL_HELPER_DIR
#define NVTOP_WSL_HELPER_DIR "/usr/lib/nvtop"
#endif
#define WSL_SHARE_DIR "/mnt/c/ProgramData/nvtop"
#define WSL_TEMP_FILE WSL_SHARE_DIR "/cpu_temp.txt"
#define WSL_HELPER_EXE WSL_SHARE_DIR "/cpu_temp_pawnio.exe"
#define WSL_SETUP_EXE WSL_SHARE_DIR "/PawnIO_setup.exe"
#define WSL_TEMP_FILE_WIN "C:\\ProgramData\\nvtop\\cpu_temp.txt"
#define WSL_SETUP_EXE_WIN "C:\\ProgramData\\nvtop\\PawnIO_setup.exe"
// The helper writes once a second; an older reading means it is not running.
#define WSL_HELPER_FRESH_SECONDS 4.0

enum cputemp_source {
  cputemp_source_none = 0,
  cputemp_source_file,
  cputemp_source_hwmon,
  cputemp_source_thermal,
};

static struct {
  enum cputemp_source source;
  char path[PATH_MAX];
  char description[192];
} probe_state = {.source = cputemp_source_none, .path = "", .description = ""};

// ------------------------------------------------------------------- helpers

static bool read_trimmed(const char *path, char *buf, size_t size) {
  FILE *file = fopen(path, "r");
  if (!file)
    return false;
  bool ok = fgets(buf, (int)size, file) != NULL;
  fclose(file);
  if (!ok) {
    buf[0] = '\0';
    return false;
  }
  size_t len = strlen(buf);
  while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ' || buf[len - 1] == '\t'))
    buf[--len] = '\0';
  return true;
}

static bool read_long(const char *path, long *value) {
  FILE *file = fopen(path, "r");
  if (!file)
    return false;
  long parsed = 0;
  bool ok = fscanf(file, "%ld", &parsed) == 1;
  fclose(file);
  if (ok)
    *value = parsed;
  return ok;
}

static bool temperature_in_range(double value) { return value > CPU_TEMP_MIN && value < CPU_TEMP_MAX; }

// --------------------------------------------------------------------- hwmon

// Chips exposing the CPU die/package temperature. Other chips (amdgpu, nvme,
// wifi, ...) live in the same hwmon class and must not be picked.
static int chip_score(const char *chip) {
  if (strcasecmp(chip, "k10temp") == 0 || strcasecmp(chip, "zenpower") == 0)
    return 100; // AMD Zen
  if (strcasecmp(chip, "coretemp") == 0)
    return 95; // Intel Core
  if (strcasecmp(chip, "cpu_thermal") == 0 || strcasecmp(chip, "cpu-thermal") == 0 ||
      strcasecmp(chip, "soc_thermal") == 0 || strcasecmp(chip, "soc-thermal") == 0)
    return 85; // ARM SoC CPU zones
  if (strcasecmp(chip, "acpitz") == 0)
    return 20;
  return -1;
}

// Labels of the input closest to the CPU as a whole, "Tctl/Tdie" on AMD and
// "Package id 0" on Intel. -1 rejects inputs of other things (Composite, edge,
// junction, ...).
static int label_score(const char *label) {
  if (strcasecmp(label, "Tctl") == 0)
    return 100;
  if (strcasecmp(label, "Package id 0") == 0)
    return 95;
  if (strcasecmp(label, "Tdie") == 0)
    return 90;
  if (strncasecmp(label, "Tccd", 4) == 0)
    return 70;
  if (strcasecmp(label, "Core 0") == 0)
    return 60;
  if (strncasecmp(label, "Core", 4) == 0)
    return 50;
  if (label[0] == '\0')
    return 40; // unlabeled input of a CPU chip: the first one is the package
  return -1;
}

static void probe_hwmon(void) {
  DIR *root = opendir("/sys/class/hwmon");
  if (!root)
    return;

  int best_score = -1;
  char best_path[PATH_MAX] = "";
  char best_description[sizeof(probe_state.description)] = "";
  struct dirent *entry;
  while ((entry = readdir(root)) != NULL) {
    if (strncmp(entry->d_name, "hwmon", 5) != 0 || entry->d_name[5] == '\0')
      continue;
    char dir_path[PATH_MAX];
    char path[PATH_MAX];
    char chip[64];
    char label[64];
    snprintf(dir_path, sizeof(dir_path), "/sys/class/hwmon/%s", entry->d_name);
    snprintf(path, sizeof(path), "%s/name", dir_path);
    if (!read_trimmed(path, chip, sizeof(chip)))
      continue;
    int chip_rank = chip_score(chip);
    if (chip_rank < 0)
      continue;

    DIR *dir = opendir(dir_path);
    if (!dir)
      continue;
    struct dirent *input_entry;
    while ((input_entry = readdir(dir)) != NULL) {
      const char *name = input_entry->d_name;
      // tempN_input, paired with tempN_label when the chip provides one
      if (strncmp(name, "temp", 4) != 0 || !isdigit((unsigned char)name[4]))
        continue;
      const char *suffix = strstr(name, "_input");
      if (!suffix || suffix[6] != '\0')
        continue;
      char prefix[32];
      size_t prefix_len = (size_t)(suffix - name);
      if (prefix_len >= sizeof(prefix))
        continue;
      memcpy(prefix, name, prefix_len);
      prefix[prefix_len] = '\0';

      snprintf(path, sizeof(path), "%s/%s_label", dir_path, prefix);
      if (!read_trimmed(path, label, sizeof(label)))
        label[0] = '\0';
      int label_rank = label_score(label);
      if (label_rank < 0)
        continue;

      int score = chip_rank * 1000 + label_rank;
      if (score > best_score) {
        best_score = score;
        snprintf(best_path, sizeof(best_path), "%s/%s", dir_path, name);
        if (label[0])
          snprintf(best_description, sizeof(best_description), "hwmon %s (%s)", chip, label);
        else
          snprintf(best_description, sizeof(best_description), "hwmon %s", chip);
      }
    }
    closedir(dir);
  }
  closedir(root);

  if (best_score >= 0) {
    probe_state.source = cputemp_source_hwmon;
    snprintf(probe_state.path, sizeof(probe_state.path), "%s", best_path);
    snprintf(probe_state.description, sizeof(probe_state.description), "%s", best_description);
  }
}

// ------------------------------------------------------------------- thermal

static int thermal_type_score(const char *type) {
  if (strcasecmp(type, "x86_pkg_temp") == 0)
    return 100; // Intel package
  if (strcasecmp(type, "cpu-thermal") == 0 || strcasecmp(type, "cpu_thermal") == 0)
    return 90;
  if (strcasecmp(type, "soc_thermal") == 0 || strcasecmp(type, "soc-thermal") == 0)
    return 80;
  if (strcasecmp(type, "acpitz") == 0)
    return 30;
  return -1;
}

static void probe_thermal(void) {
  DIR *root = opendir("/sys/class/thermal");
  if (!root)
    return;

  int best_score = -1;
  char best_path[PATH_MAX] = "";
  char best_description[sizeof(probe_state.description)] = "";
  struct dirent *entry;
  while ((entry = readdir(root)) != NULL) {
    if (strncmp(entry->d_name, "thermal_zone", 12) != 0 || entry->d_name[12] == '\0')
      continue;
    char dir_path[PATH_MAX];
    char path[PATH_MAX];
    char type[64];
    snprintf(dir_path, sizeof(dir_path), "/sys/class/thermal/%s", entry->d_name);
    snprintf(path, sizeof(path), "%s/type", dir_path);
    if (!read_trimmed(path, type, sizeof(type)))
      continue;
    int score = thermal_type_score(type);
    if (score < 0 || score <= best_score)
      continue;
    snprintf(path, sizeof(path), "%s/temp", dir_path);
    if (access(path, R_OK) != 0)
      continue;
    best_score = score;
    snprintf(best_path, sizeof(best_path), "%s", path);
    snprintf(best_description, sizeof(best_description), "thermal zone %s", type);
  }
  closedir(root);

  if (best_score >= 0) {
    probe_state.source = cputemp_source_thermal;
    snprintf(probe_state.path, sizeof(probe_state.path), "%s", best_path);
    snprintf(probe_state.description, sizeof(probe_state.description), "%s", best_description);
  }
}

// ---------------------------------------------------------------- reading

// The helper writes "<unix_time> <temperature>" lines; a bare temperature
// (single number) is accepted as always fresh.
static bool read_from_file(double *celsius) {
  FILE *file = fopen(probe_state.path, "r");
  if (!file)
    return false;
  char line[128];
  bool ok = fgets(line, sizeof(line), file) != NULL;
  fclose(file);
  if (!ok)
    return false;

  char *end = NULL;
  errno = 0;
  double first = strtod(line, &end);
  if (end == line || errno != 0)
    return false;
  while (*end == ' ' || *end == '\t')
    ++end;

  double value = first;
  if (*end != '\0' && *end != '\n' && *end != '\r') {
    char *second_end = NULL;
    double second = strtod(end, &second_end);
    if (second_end == end)
      return false;
    value = second;
    double stamp = first;
    if (stamp > 1e12)
      stamp /= 1000.0; // milliseconds instead of seconds
    double age = difftime(time(NULL), (time_t)stamp);
    if (age > CPU_TEMP_FILE_MAX_AGE || age < -60.0)
      return false; // helper stopped or clock mismatch
  }

  if (!temperature_in_range(value))
    return false;
  *celsius = value;
  return true;
}

// Both hwmon tempN_input and thermal_zoneN/temp are in millidegrees Celsius.
static bool read_from_sensor(double *celsius) {
  long raw = 0;
  if (!read_long(probe_state.path, &raw))
    return false;
  double value = (double)raw / 1000.0;
  if (!temperature_in_range(value))
    return false;
  *celsius = value;
  return true;
}

// ------------------------------------------------------------------ WSL helper

static bool running_in_wsl(void) {
  if (getenv("WSL_DISTRO_NAME") || getenv("WSL_INTEROP"))
    return true;
  char version[256];
  if (!read_trimmed("/proc/version", version, sizeof(version)))
    return false;
  return strstr(version, "Microsoft") != NULL || strstr(version, "WSL") != NULL;
}

// Copies the bundled helper next to Windows, leaving an identical copy alone.
// A running executable cannot be overwritten on Windows, so a changed file is
// staged and renamed over, moving the old one aside if needed.
static bool copy_helper_file(const char *src, const char *dst) {
  struct stat src_st;
  struct stat dst_st;
  if (stat(src, &src_st) != 0)
    return false;
  if (stat(dst, &dst_st) == 0 && dst_st.st_size == src_st.st_size)
    return true;

  char tmp[PATH_MAX];
  if (snprintf(tmp, sizeof(tmp), "%s.new", dst) >= (int)sizeof(tmp))
    return false;
  FILE *in = fopen(src, "rb");
  if (!in)
    return false;
  FILE *out = fopen(tmp, "wb");
  if (!out) {
    fclose(in);
    return false;
  }
  char buffer[65536];
  bool ok = true;
  size_t n;
  while ((n = fread(buffer, 1, sizeof(buffer), in)) > 0) {
    if (fwrite(buffer, 1, n, out) != n) {
      ok = false;
      break;
    }
  }
  if (ferror(in))
    ok = false;
  fclose(in);
  if (fclose(out) != 0)
    ok = false;
  if (!ok) {
    unlink(tmp);
    return false;
  }
  (void)chmod(tmp, 0755); // Windows programs are executed through WSL interop
  if (rename(tmp, dst) == 0)
    return true;

  char old[PATH_MAX];
  if (snprintf(old, sizeof(old), "%s.old", dst) < (int)sizeof(old) && rename(dst, old) == 0 &&
      rename(tmp, dst) == 0)
    return true;
  unlink(tmp);
  // An older copy may already be there and still usable.
  return access(dst, F_OK) == 0;
}

static bool file_fresh(const char *path, double max_age_seconds) {
  struct stat st;
  if (stat(path, &st) != 0)
    return false;
  double age = difftime(time(NULL), st.st_mtime);
  return age >= -5.0 && age <= max_age_seconds;
}

static void spawn_wsl_helper(void) {
  pid_t pid = fork();
  if (pid < 0)
    return;
  if (pid > 0) {
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
      ;
    return;
  }
  // Detach from nvtop: the helper shows its own UAC prompt and keeps serving.
  setsid();
  pid_t grandchild = fork();
  if (grandchild != 0)
    _exit(0);
  int devnull = open("/dev/null", O_RDWR);
  if (devnull >= 0) {
    dup2(devnull, STDIN_FILENO);
    dup2(devnull, STDOUT_FILENO);
    dup2(devnull, STDERR_FILENO);
    if (devnull > STDERR_FILENO)
      close(devnull);
  }
  execl(WSL_HELPER_EXE, WSL_HELPER_EXE, "1000", "0", "--out", WSL_TEMP_FILE_WIN, "--setup", WSL_SETUP_EXE_WIN,
        (char *)NULL);
  _exit(127);
}

static bool probe_wsl_helper(void) {
  if (mkdir(WSL_SHARE_DIR, 0755) != 0 && errno != EEXIST && access(WSL_SHARE_DIR, W_OK) != 0)
    return false;

  char bundled[PATH_MAX];
  snprintf(bundled, sizeof(bundled), "%s/cpu_temp_pawnio.exe", NVTOP_WSL_HELPER_DIR);
  if (access(bundled, R_OK) != 0)
    return false;
  if (!copy_helper_file(bundled, WSL_HELPER_EXE) && access(WSL_HELPER_EXE, F_OK) != 0)
    return false;

  snprintf(bundled, sizeof(bundled), "%s/PawnIO_setup.exe", NVTOP_WSL_HELPER_DIR);
  if (access(bundled, R_OK) == 0)
    copy_helper_file(bundled, WSL_SETUP_EXE);

  probe_state.source = cputemp_source_file;
  snprintf(probe_state.path, sizeof(probe_state.path), "%s", WSL_TEMP_FILE);
  snprintf(probe_state.description, sizeof(probe_state.description), "WSL helper %s", WSL_TEMP_FILE);

  if (!file_fresh(WSL_TEMP_FILE, WSL_HELPER_FRESH_SECONDS))
    spawn_wsl_helper();
  return true;
}

// -------------------------------------------------------------------- public

void cputemp_init(void) {
  probe_state.source = cputemp_source_none;
  probe_state.path[0] = '\0';
  probe_state.description[0] = '\0';

  const char *env_path = getenv(CPU_TEMP_FILE_ENV);
  if (env_path && env_path[0]) {
    probe_state.source = cputemp_source_file;
    snprintf(probe_state.path, sizeof(probe_state.path), "%s", env_path);
    snprintf(probe_state.description, sizeof(probe_state.description), "file %s", env_path);
    return;
  }

  // WSL: use the bundled Windows helper and start it if it is not running.
  if (running_in_wsl() && probe_wsl_helper())
    return;

  // A compiled-in helper file wins when it is already being written; if not,
  // fall through to the real sensors, and use the file source as a last resort
  // so that the reading appears as soon as the helper starts.
  const char *default_path = NVTOP_CPU_TEMP_FILE_DEFAULT;
  bool have_default = default_path[0] != '\0';
  if (have_default && access(default_path, R_OK) == 0) {
    probe_state.source = cputemp_source_file;
    snprintf(probe_state.path, sizeof(probe_state.path), "%s", default_path);
    snprintf(probe_state.description, sizeof(probe_state.description), "file %s", default_path);
    return;
  }

  probe_hwmon();
  if (probe_state.source == cputemp_source_none)
    probe_thermal();

  if (probe_state.source == cputemp_source_none && have_default) {
    probe_state.source = cputemp_source_file;
    snprintf(probe_state.path, sizeof(probe_state.path), "%s", default_path);
    snprintf(probe_state.description, sizeof(probe_state.description), "file %s", default_path);
  }
}

bool cputemp_read(double *celsius) {
  double value = 0.;
  bool ok = false;
  switch (probe_state.source) {
  case cputemp_source_file:
    ok = read_from_file(&value);
    break;
  case cputemp_source_hwmon:
  case cputemp_source_thermal:
    ok = read_from_sensor(&value);
    break;
  case cputemp_source_none:
  default:
    return false;
  }
  if (!ok)
    return false;
  if (celsius)
    *celsius = value;
  return true;
}

const char *cputemp_source_description(void) {
  return probe_state.description[0] ? probe_state.description : "none";
}
