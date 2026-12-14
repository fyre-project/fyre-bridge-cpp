cmake_minimum_required(VERSION 3.21)

project(fyre-bridge
    VERSION 0.3.0
    DESCRIPTION "Shared hardened C++20 Fyre wire bridge over crane-mock v0.3.0"
    LANGUAGES CXX
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(FYRE_BRIDGE_BUILD_TESTS "Build fyre-bridge-cpp CTest suite" ${PROJECT_IS_TOP_LEVEL})
option(FYRE_BRIDGE_WERROR "Treat compiler warnings as errors when building fyre-bridge" OFF)
set(FYRE_CRANE_MOCK_DIR "" CACHE PATH "Optional override path to crane-mock root or dist directory")
set(FYRE_TCK_DIR "" CACHE PATH "Optional path to fyre-tck repository for golden fixture tests")

find_package(Threads REQUIRED)

# ---- Locate crane-mock v0.3.0 header and target-platform static archive ----

if(FYRE_CRANE_MOCK_DIR)
    set(_fyre_crane_root "${FYRE_CRANE_MOCK_DIR}")
else()
    set(_fyre_crane_root "${CMAKE_CURRENT_SOURCE_DIR}/third_party/crane-mock")
endif()

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _fyre_arch)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    if(CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES MATCHES ";")
        string(TOLOWER "${CMAKE_OSX_ARCHITECTURES}" _fyre_arch)
    endif()
    if(_fyre_arch STREQUAL "arm64" OR _fyre_arch STREQUAL "aarch64")
        set(_fyre_crane_platform "macos-arm64")
    elseif(_fyre_arch STREQUAL "x86_64" OR _fyre_arch STREQUAL "amd64")
        set(_fyre_crane_platform "macos-x86_64")
    else()
        message(FATAL_ERROR "Unsupported macOS architecture for crane-mock: ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(_fyre_arch STREQUAL "x86_64" OR _fyre_arch STREQUAL "amd64")
        set(_fyre_crane_platform "linux-x86_64")
    elseif(_fyre_arch STREQUAL "aarch64" OR _fyre_arch STREQUAL "arm64")
        set(_fyre_crane_platform "linux-aarch64")
    else()
        message(FATAL_ERROR "Unsupported Linux architecture for crane-mock: ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if(_fyre_arch STREQUAL "arm64" OR _fyre_arch STREQUAL "aarch64")
        set(_fyre_crane_platform "windows-aarch64")
    elseif(_fyre_arch STREQUAL "x86_64" OR _fyre_arch STREQUAL "amd64")
        set(_fyre_crane_platform "windows-x86_64")
    else()
        message(FATAL_ERROR "Unsupported Windows architecture for crane-mock: ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
else()
    message(FATAL_ERROR "Unsupported host OS for crane-mock: ${CMAKE_SYSTEM_NAME}")
endif()

# Resolve crane_mock.h (supports repo root, third_party/crane-mock, or dist/ dir)
if(EXISTS "${_fyre_crane_root}/include/crane_mock.h")
    set(FYRE_CRANE_MOCK_INCLUDE_DIR "${_fyre_crane_root}/include")
elseif(EXISTS "${_fyre_crane_root}/dist/include/crane_mock.h")
    set(FYRE_CRANE_MOCK_INCLUDE_DIR "${_fyre_crane_root}/dist/include")
else()
    message(FATAL_ERROR
        "Missing crane_mock.h under '${_fyre_crane_root}'. "
        "Run ./scripts/sync-crane-mock.sh or pass -DFYRE_CRANE_MOCK_DIR=...")
endif()

# Resolve libcrane_mock.a (supports dist/native/<plat>, native/<plat>, or lib/<plat>)
if(EXISTS "${_fyre_crane_root}/dist/native/${_fyre_crane_platform}/libcrane_mock.a")
    set(FYRE_CRANE_MOCK_LIBRARY "${_fyre_crane_root}/dist/native/${_fyre_crane_platform}/libcrane_mock.a")
elseif(EXISTS "${_fyre_crane_root}/native/${_fyre_crane_platform}/libcrane_mock.a")
    set(FYRE_CRANE_MOCK_LIBRARY "${_fyre_crane_root}/native/${_fyre_crane_platform}/libcrane_mock.a")
elseif(EXISTS "${_fyre_crane_root}/lib/${_fyre_crane_platform}/libcrane_mock.a")
    set(FYRE_CRANE_MOCK_LIBRARY "${_fyre_crane_root}/lib/${_fyre_crane_platform}/libcrane_mock.a")
else()
    message(FATAL_ERROR
        "Missing libcrane_mock.a for platform '${_fyre_crane_platform}' under '${_fyre_crane_root}'. "
        "Run ./scripts/sync-crane-mock.sh or pass -DFYRE_CRANE_MOCK_DIR=...")
endif()

if(NOT TARGET fyre::crane_mock)
    add_library(fyre::crane_mock STATIC IMPORTED GLOBAL)
    set_target_properties(fyre::crane_mock PROPERTIES
        IMPORTED_LOCATION "${FYRE_CRANE_MOCK_LIBRARY}"
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(fyre::crane_mock PROPERTIES
            INTERFACE_LINK_LIBRARIES "Threads::Threads"
        )
    endif()
endif()

# ---- Library Target: fyre-bridge (exported as fyre::bridge) ----------------

add_library(fyre-bridge STATIC
    include/fyre/bridge/types.hpp
    include/fyre/bridge/wire_codec.hpp
    include/fyre/bridge/geometry.hpp
    include/fyre/bridge/event_queue.hpp
    include/fyre/bridge/engine_host.hpp
    include/fyre/bridge/node_store.hpp
    include/fyre/bridge/lifecycle_store.hpp
    include/fyre/bridge/url_sanitizer.hpp
    include/fyre/bridge/bridge.hpp
    src/wire_codec.cpp
    src/geometry.cpp
    src/event_queue.cpp
    src/bridge_stateless.cpp
    src/mock_host.cpp
    src/node_store.cpp
    src/url_sanitizer.cpp
    src/lifecycle_store.cpp
)

add_library(fyre::bridge ALIAS fyre-bridge)

set_target_properties(fyre-bridge PROPERTIES
    EXPORT_NAME bridge
    OUTPUT_NAME fyre-bridge
    VERSION ${PROJECT_VERSION}
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

target_compile_features(fyre-bridge PUBLIC cxx_std_20)

target_include_directories(fyre-bridge
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        "${FYRE_CRANE_MOCK_INCLUDE_DIR}"
)

target_link_libraries(fyre-bridge
    PUBLIC
        Threads::Threads
    PRIVATE
        fyre::crane_mock
)

if(MSVC)
    target_compile_options(fyre-bridge PRIVATE /W4)
    if(FYRE_BRIDGE_WERROR)
        target_compile_options(fyre-bridge PRIVATE /WX)
    endif()
else()
    target_compile_options(fyre-bridge PRIVATE -Wall -Wextra -Wpedantic)
    if(FYRE_BRIDGE_WERROR)
        target_compile_options(fyre-bridge PRIVATE -Werror)
    endif()
endif()

# ---- CMake Package Install & Export ----------------------------------------

install(TARGETS fyre-bridge
    EXPORT fyre-bridgeTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

install(FILES "${FYRE_CRANE_MOCK_LIBRARY}"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RENAME libcrane_mock.a
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

set(_fyre_cmake_install_dir "${CMAKE_INSTALL_LIBDIR}/cmake/fyre-bridge")

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fyre-bridgeConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/fyre-bridgeConfig.cmake"
    INSTALL_DESTINATION "${_fyre_cmake_install_dir}"
    PATH_VARS CMAKE_INSTALL_LIBDIR
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/fyre-bridgeConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(EXPORT fyre-bridgeTargets
    FILE fyre-bridgeTargets.cmake
    NAMESPACE fyre::
    DESTINATION "${_fyre_cmake_install_dir}"
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/fyre-bridgeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/fyre-bridgeConfigVersion.cmake"
    DESTINATION "${_fyre_cmake_install_dir}"
)

# ---- CTest Suite -----------------------------------------------------------

if(FYRE_BRIDGE_BUILD_TESTS)
    include(CTest)

    if(FYRE_TCK_DIR)
        set(_fyre_tck_fixtures "${FYRE_TCK_DIR}/fixtures")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../fyre-tck/fixtures/wire/manifest.json")
        set(_fyre_tck_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/../fyre-tck/fixtures")
    else()
        set(_fyre_tck_fixtures "")
    endif()

    add_executable(fyre_bridge_tests
        tests/fyre_bridge_tests.cpp
    )

    set_target_properties(fyre_bridge_tests PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )

    target_link_libraries(fyre_bridge_tests
        PRIVATE
            fyre::bridge
    )

    if(_fyre_tck_fixtures)
        target_compile_definitions(fyre_bridge_tests
            PRIVATE
                FYRE_TCK_FIXTURES_DIR="${_fyre_tck_fixtures}"
        )
    endif()

    if(MSVC)
        target_compile_options(fyre_bridge_tests PRIVATE /W4)
        if(FYRE_BRIDGE_WERROR)
            target_compile_options(fyre_bridge_tests PRIVATE /WX)
        endif()
    else()
        target_compile_options(fyre_bridge_tests PRIVATE -Wall -Wextra -Wpedantic)
        if(FYRE_BRIDGE_WERROR)
            target_compile_options(fyre_bridge_tests PRIVATE -Werror)
        endif()
    endif()

    add_test(NAME fyre_bridge_wire_tck COMMAND fyre_bridge_tests --suite wire)
    add_test(NAME fyre_bridge_cabi_and_ffi COMMAND fyre_bridge_tests --suite cabi)
    add_test(NAME fyre_bridge_store_atomicity COMMAND fyre_bridge_tests --suite store)
    add_test(NAME fyre_bridge_security_urls COMMAND fyre_bridge_tests --suite security)
    add_test(NAME fyre_bridge_lifecycle_origins COMMAND fyre_bridge_tests --suite lifecycle)
endif()
