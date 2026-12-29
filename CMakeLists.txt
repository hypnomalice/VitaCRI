# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

if(DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
endif()

project(VitaCRI VERSION 1.0.0 LANGUAGES C)

if(NOT VITA)
    message(FATAL_ERROR "VitaCRI requires the PS Vita (VitaSDK) toolchain")
endif()

add_library(VitaCRI STATIC
    src/vcri_adx.c
    src/vcri_afs.c
    src/vcri_sfd.c
)
add_library(VitaCRI::VitaCRI ALIAS VitaCRI)

set_target_properties(VitaCRI PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)

target_include_directories(VitaCRI
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(VitaCRI PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -ffunction-sections -fdata-sections
    -mcpu=cortex-a9 -mfpu=neon
)

target_link_libraries(VitaCRI PUBLIC
    SceLibKernel_stub
    m
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS VitaCRI
    EXPORT VitaCRITargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/vitacri DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT VitaCRITargets
    FILE VitaCRITargets.cmake
    NAMESPACE VitaCRI::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaCRI
)
configure_package_config_file(
    cmake/VitaCRIConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/VitaCRIConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaCRI
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/VitaCRIConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/VitaCRIConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/VitaCRIConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaCRI
)
configure_file(
    cmake/vitacri.pc.in
    "${CMAKE_CURRENT_BINARY_DIR}/vitacri.pc"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vitacri.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)
