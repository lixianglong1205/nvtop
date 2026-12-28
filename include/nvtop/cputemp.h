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

#ifndef NVTOP_CPUTEMP_H_
#define NVTOP_CPUTEMP_H_

#include <stdbool.h>

// Reads the current CPU temperature (degrees Celsius) from the first source
// that works, in this order:
//   1. the file named by the NVTOP_CPU_TEMP_FILE environment variable, written
//      by a helper on the host (e.g. a Windows helper when running under WSL)
//   2. under WSL, the bundled Windows helper: copied to the Windows side and
//      started here when needed, its reading file is then used
//   3. the CPU chip in /sys/class/hwmon (k10temp, zenpower, coretemp, ...)
//   4. the CPU zone in /sys/class/thermal (x86_pkg_temp, cpu-thermal, ...)
// Only read-only accesses to these interfaces are performed.
void cputemp_init(void);

// Reads the current CPU temperature in degrees Celsius. Returns false and
// leaves *celsius untouched when no source is configured, the helper file is
// missing or stale, or the sensor value is out of range.
bool cputemp_read(double *celsius);

// Description of the source chosen by cputemp_init, "none" when there is none.
const char *cputemp_source_description(void);

#endif // NVTOP_CPUTEMP_H_
