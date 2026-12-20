# Wii U toolchain for the dependency build.
# Same setup as devkitPro's cmake/WiiU.cmake, but does not reject Windows
# hosts, so the script can use any working CMake installation.
cmake_minimum_required(VERSION 3.13)

if(NOT CMAKE_SYSTEM_NAME)
    set(CMAKE_SYSTEM_NAME CafeOS)
endif()

if(NOT DEFINED ENV{DEVKITPRO})
    set(DEVKITPRO "/opt/devkitpro")
else()
    set(DEVKITPRO "$ENV{DEVKITPRO}")
endif()
list(APPEND CMAKE_MODULE_PATH "${DEVKITPRO}/cmake")

set(CMAKE_USER_MAKE_RULES_OVERRIDE "${DEVKITPRO}/cmake/dkp-rule-overrides.cmake")
include(dkp-toolchain-common)
set(DKP_BIN2S_ALIGNMENT 32)
__dkp_toolchain(devkitPPC ppc powerpc-eabi)
set(DKP_INSTALL_PREFIX_INIT ${DEVKITPRO}/portlibs/ppc)

set(WUT_ROOT ${DEVKITPRO}/wut)
set(DKP_INSTALL_PREFIX_INIT ${DEVKITPRO}/portlibs/wiiu)

__dkp_platform_prefix(
    ${DEVKITPRO}/portlibs/wiiu
    ${DEVKITPRO}/portlibs/ppc
    ${WUT_ROOT}
)

find_program(PKG_CONFIG_EXECUTABLE NAMES powerpc-eabi-pkg-config HINTS "${DEVKITPRO}/portlibs/wiiu/bin")
if (NOT PKG_CONFIG_EXECUTABLE)
    message(FATAL_ERROR "Could not find powerpc-eabi-pkg-config: try installing wiiu-pkg-config")
endif()

find_program(WUT_ELF2RPL_EXE NAMES elf2rpl HINTS "${DEVKITPRO}/tools/bin")
find_program(WUT_WUHBTOOL_EXE NAMES wuhbtool HINTS "${DEVKITPRO}/tools/bin")
find_program(WUT_RPLEXPORTGEN_EXE NAMES rplexportgen HINTS "${DEVKITPRO}/tools/bin")
find_program(WUT_RPLIMPORTGEN_EXE NAMES rplimportgen HINTS "${DEVKITPRO}/tools/bin")

set(CMAKE_C_FLAGS_INIT "-pipe")
set(CMAKE_CXX_FLAGS_INIT "-pipe")
