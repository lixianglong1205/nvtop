cmake_minimum_required(VERSION 3.18)

#///////////////////////////////////////////////////////////////////#
#                              PROJECT                              #
#///////////////////////////////////////////////////////////////////#

project(nvtop VERSION 4.0.0
  LANGUAGES C CXX)

option(NVTOP_BUILD_LAYOUT_PREVIEW "Build the interactive layout preview with simulated GPUs" OFF)
option(NVTOP_BUILD_AGGREGATOR "Build nvtop-aggregate when the C++ compiler has C++17 and threads are available" ON)
set(NVTOP_CPU_TEMP_FILE_DEFAULT "" CACHE STRING
  "Helper-written CPU temperature file read by default (empty: use hwmon/thermal sysfs)")
option(NVTOP_BUNDLE_WSL_CPU_HELPER "Bundle the Windows CPU temperature helper and PawnIO setup for WSL" ON)
set(NVTOP_WSL_HELPER_DIR "${CMAKE_INSTALL_PREFIX}/lib/nvtop" CACHE PATH
  "Installed directory holding the bundled WSL CPU temperature helper")

set(default_build_type "Release")
# Default build type
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "Setting build type to '${default_build_type}' as none was specified.")
  set(CMAKE_BUILD_TYPE "${default_build_type}" CACHE
    STRING "Choose the type of build." FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
  "Debug" "Release" "MinSizeRel" "RelWithDebInfo")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

#///////////////////////////////////////////////////////////////////#
#                           DEPENDENCIES                            #
#///////////////////////////////////////////////////////////////////#

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules ${CMAKE_CURRENT_SOURCE_DIR}/cmake)

set(CURSES_NEED_NCURSES TRUE)
# Try to find ncurses with unicode support first
set(CURSES_NEED_WIDE TRUE)
find_package(Curses QUIET)
if (NOT CURSES_FOUND)
  # Fallback to regular ncurses library, which may also support unicode!
  set(CURSES_NEED_WIDE FALSE)
  find_package(Curses REQUIRED)
endif()

add_library(ncurses INTERFACE IMPORTED)
set_property(TARGET ncurses PROPERTY
  INTERFACE_INCLUDE_DIRECTORIES ${CURSES_INCLUDE_DIRS})
set_property(TARGET ncurses PROPERTY
  INTERFACE_LINK_LIBRARIES ${CURSES_LIBRARIES})
# Only use the wide character API when the curses library found provides it.
# Which search succeeded does not tell: the header may enable the API for a
# narrow library (e.g. with a curses.h shared by both), a narrow library found
# by an earlier configure stays cached for the wide search, and some systems
# ship the wide functions in a library named ncurses. So build and link a
# program calling them. Checked on every configure, as the library may change.
# When it works, the code is built with NVTOP_HAVE_WIDE_CURSES, its only wide
# character switch, and with what makes the header declare the wide API, which
# it otherwise derives from the platform's feature-test macros:
# NCURSES_WIDECHAR, or _XOPEN_SOURCE_EXTENDED for older headers. The program is
# built the same way.
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_INCLUDES ${CURSES_INCLUDE_DIRS})
set(CMAKE_REQUIRED_DEFINITIONS -DNCURSES_WIDECHAR=1 -D_XOPEN_SOURCE_EXTENDED=1 -DNCURSES_ENABLE_STDBOOL_H=1)
set(CMAKE_REQUIRED_LIBRARIES ${CURSES_LIBRARIES})
unset(NVTOP_CURSES_HAS_WIDE_API CACHE)
check_c_source_compiles("
#include <ncurses.h>
#include <wchar.h>
int main(void) {
  cchar_t cell;
  wchar_t text[2] = {L'a', 0};
  setcchar(&cell, text, 0, 0, NULL);
  wadd_wch(stdscr, &cell);
  mvwin_wch(stdscr, 0, 0, &cell);
  getcchar(&cell, text, NULL, NULL, NULL);
  return waddnwstr(stdscr, text, 1);
}" NVTOP_CURSES_HAS_WIDE_API)
unset(CMAKE_REQUIRED_INCLUDES)
unset(CMAKE_REQUIRED_DEFINITIONS)
unset(CMAKE_REQUIRED_LIBRARIES)
if (NVTOP_CURSES_HAS_WIDE_API)
  set_property(TARGET ncurses PROPERTY
    INTERFACE_COMPILE_DEFINITIONS NVTOP_HAVE_WIDE_CURSES=1 NCURSES_WIDECHAR=1 _XOPEN_SOURCE_EXTENDED=1)
endif()
add_compile_definitions(NCURSES_ENABLE_STDBOOL_H=1)

#///////////////////////////////////////////////////////////////////#
#                        COMPILATION OPTIONS                        #
#///////////////////////////////////////////////////////////////////#

# Use full RPATH on build tree
set(CMAKE_SKIP_BUILD_RPATH FALSE)
# Do not build with install RPATH
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
# Set the RPATH when install
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
# Only set RPATH if the installation directory is not a system directory
LIST(FIND
  CMAKE_PLATFORM_IMPLICIT_LINK_DIRECTORIES "${CMAKE_INSTALL_PREFIX}/lib"
  isSystemDir)
if("${isSystemDir}" STREQUAL "-1")
  set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/lib")
else()
  set(CMAKE_INSTALL_RPATH "")
endif()

# The default of each backend: off unless the build enables it below. An unset
# default makes option() OFF, so Apple and Ascend builds only build their own
# backend, and a new backend enabled in the else() branch stays off for them.
if(APPLE)
  set(APPLE_SUPPORT_DEFAULT ON)
elseif(ASCEND_SUPPORT)
  # An Ascend build only monitors Ascend devices
  set(ASCEND_SUPPORT_DEFAULT ON)
else()
  set(NVIDIA_SUPPORT_DEFAULT ON)
  set(AMDGPU_SUPPORT_DEFAULT ON)
  set(RADEON_SUPPORT_DEFAULT ON)
  set(INTEL_SUPPORT_DEFAULT ON)
  set(V3D_SUPPORT_DEFAULT ON)
  set(MSM_SUPPORT_DEFAULT ON)
  set(PANFROST_SUPPORT_DEFAULT ON)
  set(PANTHOR_SUPPORT_DEFAULT ON)
  set(METAX_SUPPORT_DEFAULT ON)
  set(IXML_SUPPORT_DEFAULT ON)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # TPU, Enflame GCU, Gaudi and T-Head PPU support is only available on Linux
    # Check for libtpuinfo.so to set the default for TPU support
    find_library(LIBTPUINFO
      NAMES libtpuinfo.so
      PATHS /usr/lib /usr/lib64 /usr/local/lib /usr/local/lib64
      HINTS ${CMAKE_INSTALL_PREFIX}/lib ${CMAKE_INSTALL_PREFIX}/lib64 lib lib64
    )
    if(LIBTPUINFO)
      set(TPU_SUPPORT_DEFAULT ON)
    endif()
    set(ENFLAME_SUPPORT_DEFAULT ON)
    set(GAUDI_SUPPORT_DEFAULT ON)
    set(PPU_SUPPORT_DEFAULT ON)

    # Rockchip support is only available on Linux on arm
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "armv7" OR CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64")
      set(ROCKCHIP_SUPPORT_DEFAULT ON)
    endif()

    # NVIDIA Tegra (Jetson) support through the nvgpu driver is only available
    # on Linux. It only reads sysfs, so it is also built where no Tegra exists.
    set(TEGRA_SUPPORT_DEFAULT ON)

    # Intel NPU (intel_vpu), AMD NPU (amdxdna), Qualcomm Cloud AI (qaic) and
    # Tenstorrent (tt-kmd) support is only available on Linux
    set(INTEL_NPU_SUPPORT_DEFAULT ON)
    set(AMD_NPU_SUPPORT_DEFAULT ON)
    set(QUALCOMM_CLOUD_AI_SUPPORT_DEFAULT ON)
    set(TENSTORRENT_SUPPORT_DEFAULT ON)
    set(NOUVEAU_SUPPORT_DEFAULT ON)
  endif()
endif()

option(NVIDIA_SUPPORT "Build support for NVIDIA GPUs through libnvml" ${NVIDIA_SUPPORT_DEFAULT})
option(NOUVEAU_SUPPORT "Build support for NVIDIA GPUs through the nouveau driver" ${NOUVEAU_SUPPORT_DEFAULT})
option(AMDGPU_SUPPORT "Build support for AMD GPUs through amdgpu driver" ${AMDGPU_SUPPORT_DEFAULT})
option(RADEON_SUPPORT "Build support for ATI/AMD GPUs through radeon driver" ${RADEON_SUPPORT_DEFAULT})
option(INTEL_SUPPORT "Build support for Intel GPUs through i915 or xe driver" ${INTEL_SUPPORT_DEFAULT})
option(MSM_SUPPORT "Build support for Adreno GPUs through msm driver" ${MSM_SUPPORT_DEFAULT})
option(APPLE_SUPPORT "Build support for Apple GPUs through Metal" ${APPLE_SUPPORT_DEFAULT})
option(PANFROST_SUPPORT "Build support for Mali GPUs through panfrost driver" ${PANFROST_SUPPORT_DEFAULT})
option(PANTHOR_SUPPORT "Build support for Mali GPUs through panthor driver" ${PANTHOR_SUPPORT_DEFAULT})
option(ASCEND_SUPPORT "Build support for Ascend NPUs through Ascend DCMI" ${ASCEND_SUPPORT_DEFAULT})
option(V3D_SUPPORT "Build support for Raspberrypi through v3d" ${V3D_SUPPORT_DEFAULT})
option(TPU_SUPPORT "Build support for Google TPUs through GRPC" ${TPU_SUPPORT_DEFAULT})
option(ROCKCHIP_SUPPORT "Enable support for Rockchip NPU" ${ROCKCHIP_SUPPORT_DEFAULT})
option(TEGRA_SUPPORT "Build support for NVIDIA Tegra (Jetson) GPUs through the nvgpu driver" ${TEGRA_SUPPORT_DEFAULT})
option(INTEL_NPU_SUPPORT "Build support for Intel NPUs through the intel_vpu driver" ${INTEL_NPU_SUPPORT_DEFAULT})
option(AMD_NPU_SUPPORT "Build support for AMD NPUs through the amdxdna driver" ${AMD_NPU_SUPPORT_DEFAULT})
option(QUALCOMM_CLOUD_AI_SUPPORT "Build support for Qualcomm Cloud AI accelerators through the qaic driver" ${QUALCOMM_CLOUD_AI_SUPPORT_DEFAULT})
option(QUALCOMM_CLOUD_AI_QMONITOR_SUPPORT "Use the Qualcomm QMonitor SDK for Qualcomm Cloud AI utilization when available" ON)
option(METAX_SUPPORT "Build support for MetaX GPUs through libmxsml" ${METAX_SUPPORT_DEFAULT})
option(ENFLAME_SUPPORT "Build support for Enflame GCUs through libefml" ${ENFLAME_SUPPORT_DEFAULT})
option(TENSTORRENT_SUPPORT "Build support for Tenstorrent accelerators through tt-kmd" ${TENSTORRENT_SUPPORT_DEFAULT})
option(IXML_SUPPORT "Build support for Iluvatar CoreX GPUs through libixml" ${IXML_SUPPORT_DEFAULT})
option(GAUDI_SUPPORT "Build support for Intel Gaudi HPUs through libhlml" ${GAUDI_SUPPORT_DEFAULT})

option(PPU_SUPPORT "Build support for T-Head PPUs through libhgml" ${PPU_SUPPORT_DEFAULT})

if(GAUDI_SUPPORT)
  check_c_source_compiles("
    #include <drm/habanalabs_accel.h>
    int main(void) {
      struct hl_info_hw_ip_info info = { .reserved_dram_size = 0 };
      struct hl_info_args args = { .op = HL_INFO_HW_IP_INFO };
      return (int)(info.reserved_dram_size + args.op + DRM_IOCTL_HL_INFO);
    }" NVTOP_GAUDI_HAS_RESERVED_DRAM_SIZE)
endif()

add_subdirectory(src)

#///////////////////////////////////////////////////////////////////#
#                             INSTALL                               #
#///////////////////////////////////////////////////////////////////#

string(TIMESTAMP TODAY_MANPAGE "%B %Y")
string(TIMESTAMP TODAY_ISO_8601 "%Y-%m-%d")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/manpage/nvtop.in"
  "${CMAKE_CURRENT_BINARY_DIR}/manpage/nvtop"
  IMMEDIATE @ONLY)
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/desktop/nvtop.metainfo.xml.in"
  "${CMAKE_CURRENT_BINARY_DIR}/desktop/io.github.syllo.nvtop.metainfo.xml"
  IMMEDIATE @ONLY)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/manpage/nvtop"
  DESTINATION share/man/man1/
  PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ
  RENAME nvtop.1)
if(NVTOP_AGGREGATOR_BUILT)
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/manpage/nvtop-aggregate.in"
    "${CMAKE_CURRENT_BINARY_DIR}/manpage/nvtop-aggregate"
    IMMEDIATE @ONLY)
  install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/manpage/nvtop-aggregate"
    DESTINATION share/man/man1/
    PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ
    RENAME nvtop-aggregate.1)
endif()
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/desktop/nvtop.svg"
  DESTINATION share/icons/hicolor/scalable/apps
  PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/desktop/nvtop.desktop"
  DESTINATION share/applications
  PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/desktop/io.github.syllo.nvtop.metainfo.xml"
  DESTINATION share/metainfo
  PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)

# Windows CPU temperature helper and the PawnIO installer it can run when the
# driver is missing. nvtop copies and starts them by itself when running in WSL.
if(NVTOP_BUNDLE_WSL_CPU_HELPER)
  set(NVTOP_WSL_HELPER_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/poc/cpu_temp_pawnio.exe"
    "${CMAKE_CURRENT_SOURCE_DIR}/poc/vendor/PawnIO_setup.exe")
  foreach(NVTOP_WSL_HELPER_FILE IN LISTS NVTOP_WSL_HELPER_FILES)
    if(NOT EXISTS "${NVTOP_WSL_HELPER_FILE}")
      message(FATAL_ERROR "Missing bundled WSL CPU helper file: ${NVTOP_WSL_HELPER_FILE}")
    endif()
  endforeach()
  install(FILES ${NVTOP_WSL_HELPER_FILES}
    DESTINATION lib/nvtop
    PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cmake_uninstall.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
  IMMEDIATE @ONLY)
add_custom_target(uninstall
  COMMAND ${CMAKE_COMMAND} -P
  ${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake)

#///////////////////////////////////////////////////////////////////#
#                             TESTING                               #
#///////////////////////////////////////////////////////////////////#


if (NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  option(BUILD_TESTING "Build tests" OFF)
endif()
include(CTest)
add_subdirectory(tests)

#///////////////////////////////////////////////////////////////////#
#                             PACKAGING                             #
#///////////////////////////////////////////////////////////////////#

set(CPACK_PACKAGE_NAME "nvtop")
set(CPACK_PACKAGE_VENDOR "nvtop")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
  "Interactive GPU process monitor with live CPU temperature readout")
set(CPACK_PACKAGE_DESCRIPTION
  "nvtop is an htop-like interactive GPU process monitor. This build adds a live CPU temperature readout in degrees Celsius to the shortcut bar.")
set(CPACK_PACKAGE_CONTACT "nvtop maintainers")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}+cpu3")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "nvtop maintainers")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_DEPENDS
  "libc6 (>= 2.34), libncursesw6, libtinfo6, libstdc++6, libgcc-s1")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CPACK_GENERATOR "DEB")
include(CPack)
