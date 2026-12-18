
cmake_minimum_required(VERSION 4.3)

# CMake 4.3: because the vcpkg port scripts use string(JSON ... STRING_ENCODE)
# (microsoft/vcpkg#53260).

#-------------------------------------------------------------------
# Setup CMake
#-------------------------------------------------------------------
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Generate CompilationDatabase in `compile_commands.json`.
# The file is used by build tools and IntelliSense (VSCode, YouCompleteMe, etc).
set(CMAKE_EXPORT_COMPILE_COMMANDS 1)

#-------------------------------------------------------------------
# Build Options
#-------------------------------------------------------------------

option(BUILD_SHARED_LIBS    "Build shared libraries"                        OFF)
option(BUILD_FUZZERS        "Build libFuzzer targets (Clang only)"          OFF)
option(BUILD_BENCHMARKS     "Build the Catch2 benchmarks"                    ON)

# BUILD_TESTING is the CTest convention (include(CTest) uses the same name);
# enable_testing() is called in the tests section below.
option(BUILD_TESTING        "Build the C++ test suite"                       ON)

#-------------------------------------------------------------------
# Get Versioning Data
#-------------------------------------------------------------------

# vcpkg.json is the primary source for versioning data
file(READ ${CMAKE_SOURCE_DIR}/vcpkg.json VCPKG_JSON_STRING)
string(JSON APP_NAME     GET ${VCPKG_JSON_STRING} "name")
string(JSON APP_VERSION  GET ${VCPKG_JSON_STRING} "version")
string(JSON APP_LICENSE  GET ${VCPKG_JSON_STRING} "license")
string(JSON APP_DESC     GET ${VCPKG_JSON_STRING} "description")
string(JSON APP_HOMEPAGE GET ${VCPKG_JSON_STRING} "homepage")

#-------------------------------------------------------------------
# Includes before project() - Setup VCPKG
#-------------------------------------------------------------------

include(SetupVcpkg)

#-------------------------------------------------------------------
# Project
#-------------------------------------------------------------------

project(pinghq VERSION ${APP_VERSION} DESCRIPTION "pinghq - Service Status Headquarter" LANGUAGES CXX C)

#-------------------------------------------------------------------
# Build Type & Out-of-Source Guard
#-------------------------------------------------------------------

# Single-config generators (Ninja, Makefiles) need an explicit build type.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "No CMAKE_BUILD_TYPE given, defaulting to 'Debug'")
  set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "Choose the type of build." FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "RelWithDebInfo" "MinSizeRel")
endif()

# Only single-config generators are supported (Ninja in all presets).
if(CMAKE_CONFIGURATION_TYPES)
  message(FATAL_ERROR "Multi-config generators (e.g. Visual Studio) are not supported; use Ninja.")
endif()

# Never build inside the source tree.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR
    "In-source builds are not allowed.\n"
    "Configure a separate build directory, e.g.:\n"
    "  cmake --preset clang22-x64-linux-dbg-cov")
endif()
set(CMAKE_DISABLE_SOURCE_CHANGES ON)
set(CMAKE_DISABLE_IN_SOURCE_BUILD ON)

# ThinLTO links are memory-hungry: run one link at a time in LTO builds.
# Ninja only (the pools are a Ninja feature).
if(CMAKE_GENERATOR MATCHES "Ninja" AND PINGHQ_IPO_SUPPORTED AND
   CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel")
  set(CMAKE_JOB_POOLS "link=1")
  set(CMAKE_JOB_POOL_LINK "link")
endif()

# Organize targets into folders in IDE generators.
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

#-------------------------------------------------------------------
# Includes
#-------------------------------------------------------------------

include(SetupCompiler)
include(ShowBuildTargetProperties)

include(FeatureSummary)
include(GNUInstallDirs)

#-------------------------------------------------------------------
# Versionize
#-------------------------------------------------------------------

# string(TIMESTAMP) honors SOURCE_DATE_EPOCH when set, so repeated builds of
# the same source produce the same version.h (reproducible builds).
string(TIMESTAMP CURRENT_YEAR "%Y")
string(TIMESTAMP BUILD_DATE "%Y-%m-%dT%H:%M:%SZ" UTC)

configure_file("src/version.h.in" "version.h" @ONLY)

#-------------------------------------------------------------------
# Find Dependencies
#-------------------------------------------------------------------

find_package(fmt CONFIG REQUIRED)

find_package(unofficial-argon2 CONFIG REQUIRED)

# Catch2 is only needed for the test suite and the benchmarks (vcpkg feature
# "tests"; the presets enable it via VCPKG_MANIFEST_FEATURES).
if(BUILD_TESTING OR BUILD_BENCHMARKS)
  find_package(Catch2 3 CONFIG REQUIRED)
endif()

find_package(simdjson CONFIG REQUIRED)

find_package(unofficial-sqlite3 CONFIG REQUIRED)

find_package(unofficial-mongoose CONFIG REQUIRED)

find_package(OpenSSL REQUIRED)

find_package(CURL REQUIRED)

find_package(Threads REQUIRED)

#-------------------------------------------------------------------
# Setup Sources
#-------------------------------------------------------------------

set(APP_SOURCES
  src/app/main.h
  src/app/main.cpp
  src/app/cli.h
  src/app/cli.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/version.h
)

set(CORE_SOURCES
  src/core/analytics/Analytics.h
  src/core/analytics/Analytics.cpp
  src/core/alert/AlertManager.h
  src/core/alert/AlertManager.cpp
  src/core/alert/AlertTransport.h
  src/core/alert/AlertTransport.cpp
  src/core/alert/AlertDetector.h
  src/core/alert/AlertDetector.cpp
  src/core/alert/FlapDetector.h
  src/core/alert/FlapDetector.cpp
  src/core/auth/AuthManager.h
  src/core/auth/AuthManager.cpp
  src/core/auth/CommonPasswords.h
  src/core/auth/CommonPasswords.cpp
  src/core/auth/OidcHelper.h
  src/core/auth/OidcHelper.cpp
  src/core/auth/Totp.h
  src/core/auth/Totp.cpp
  src/core/db/SqliteDb.h
  src/core/db/SqliteDb.cpp
  src/core/check/CheckResult.h
  src/core/check/Checker.h
  src/core/check/Checker.cpp
  src/core/check/Ping.h
  src/core/check/PingShared.cpp
  src/core/history/CheckHistoryStore.h
  src/core/history/CheckHistoryStore.cpp
  src/core/log/SecurityLog.h
  src/core/log/SecurityLog.cpp
  src/core/config/Config.h
  src/core/config/Config.cpp
  src/core/config/Service.h
  src/core/queue/TaskQueue.h
  src/core/queue/TaskQueue.cpp
  src/core/monitor/MonitorEngine.h
  src/core/monitor/MonitorEngine.cpp
  src/core/web/HealthProbe.h
  src/core/web/HealthProbe.cpp
  src/core/web/WebServer.h
  src/core/web/WebServer.cpp
  src/core/web/SseConnectionRegistry.h
  src/core/web/SseConnectionRegistry.cpp
  src/core/scheduler/Scheduler.h
  src/core/scheduler/Scheduler.cpp
  src/core/incident/IncidentManager.h
  src/core/incident/IncidentManager.cpp
  src/core/storage/Storage.h
  src/core/storage/Storage.cpp
  src/core/status/StatusRenderer.h
  src/core/status/StatusRenderer.cpp
  src/core/status/MetricsRenderer.h
  src/core/status/MetricsRenderer.cpp
  src/core/os/Process.h
  src/core/os/Process.cpp
)

# Organize sources into folders in IDE generators (Visual Studio, Xcode, ...).
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${CORE_SOURCES})
source_group("app" FILES ${APP_SOURCES})

#-------------------------------------------------------------------
# Project-wide options                           (interface library)
#-------------------------------------------------------------------
# Shared definitions/options (UTF-8 input, FORTIFY_SOURCE, Windows defines,
# macOS libc++) live here instead of mutating the global CMAKE_CXX_FLAGS.
# Linked PUBLIC into pinghq_core, so every consumer inherits them.

add_library(pinghq_options INTERFACE)

configure_project_options(pinghq_options)

#-------------------------------------------------------------------
# Build Target: pinghq_core                         (static library)
#-------------------------------------------------------------------

add_library(pinghq_core STATIC ${CORE_SOURCES} src/core/os/VarargsShims.c src/core/os/WaitShims.c)

target_include_directories(pinghq_core PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
    # to include the generated "version.h"
    ${CMAKE_CURRENT_BINARY_DIR}
)

apply_compiler_flags(pinghq_core)

target_compile_features(pinghq_core PUBLIC cxx_std_23)

target_link_libraries(pinghq_core
  PUBLIC
    pinghq_options
    # mongoose types appear in public headers (WebServer, SSE, VarargsShims)
    unofficial::mongoose::mongoose
    Threads::Threads
  PRIVATE
    fmt::fmt
    unofficial::argon2::libargon2
    simdjson::simdjson
    unofficial::sqlite3::sqlite3
    OpenSSL::Crypto
    CURL::libcurl
)

if(WIN32)
  # AuthManager's CSPRNG uses BCryptGenRandom on Windows.
  target_link_libraries(pinghq_core PUBLIC bcrypt)
  # ICMP echo client: the Windows IP Helper API.
  target_sources(pinghq_core PRIVATE src/core/check/PingWindows.cpp)
  target_link_libraries(pinghq_core PRIVATE iphlpapi ws2_32)
endif()

if(NOT WIN32)
  target_sources(pinghq_core PRIVATE src/core/check/PingPosix.cpp)
endif()

#-------------------------------------------------------------------
# Build Target: pinghq                                  (executable)
#-------------------------------------------------------------------

add_executable(pinghq ${APP_SOURCES})

target_include_directories(pinghq PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
    # to include the generated "version.h"
    ${CMAKE_CURRENT_BINARY_DIR}
)

apply_compiler_flags(pinghq)

target_compile_features(pinghq PRIVATE cxx_std_23)

target_link_libraries(pinghq
  PRIVATE
    pinghq_core
)

show_build_target_properties(pinghq)

#-------------------------------------------------------------------
# Tests
#-------------------------------------------------------------------

if(BUILD_TESTING)

enable_testing()

#-------------------------------------------------------------------
# Build Target: all_tests                               (executable)
#-------------------------------------------------------------------

add_executable(all_tests
  tests/unit/tests_main.cpp
  tests/unit/test_config.cpp
  tests/unit/test_config_ui.cpp
  tests/unit/test_config_validation.cpp
  tests/unit/test_alert.cpp
  tests/unit/test_alert_detector.cpp
  tests/unit/test_alert_transport.cpp
  tests/unit/test_check_history.cpp
  tests/unit/test_flap_detector.cpp
  tests/unit/test_checker_http_tcp.cpp
  tests/unit/test_checker_icmp_custom.cpp
  tests/unit/test_ping.cpp
  tests/unit/test_process.cpp
  tests/unit/test_storage.cpp
  tests/unit/test_db.cpp
  tests/unit/test_resilience.cpp
  tests/unit/test_auth.cpp
  tests/unit/test_totp.cpp
  tests/unit/test_oauth.cpp
  tests/unit/test_sse.cpp
  tests/unit/test_history_web.cpp
  tests/unit/test_users_web.cpp
  tests/unit/test_analytics.cpp
  tests/unit/test_incident.cpp
  tests/unit/test_taskqueue.cpp
  tests/unit/test_scheduler.cpp
  tests/unit/test_renderer.cpp
  tests/unit/test_metrics.cpp
  tests/unit/test_security_log.cpp
  tests/unit/test_webserver.cpp
  tests/unit/test_incident_web.cpp
  tests/unit/test_rest_api.cpp
  tests/unit/test_api_contract.cpp
  tests/unit/test_engine.cpp
  tests/unit/test_engine_web.cpp
  tests/unit/test_engine_alert.cpp
  tests/unit/test_engine_flap.cpp
  tests/unit/test_cli.cpp
  tests/unit/test_health_probe.cpp
  # CLI sources are shared with the app so the tests can exercise them directly.
  src/app/cli.cpp
)

target_link_libraries(all_tests
  PRIVATE
    pinghq_core
    Catch2::Catch2WithMain
    # Used directly by the tests: simdjson for JSON assertions, mongoose for
    # the HTTP test client, OpenSSL for OIDC key fixtures.
    simdjson::simdjson
    unofficial::mongoose::mongoose
    OpenSSL::Crypto
)

# Contract tests read docs/openapi.{yaml,json} from the source tree.
target_compile_definitions(all_tests PRIVATE PINGHQ_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

apply_compiler_flags(all_tests)

# Register every Catch2 test case with CTest instead of one monolithic test.
# Mongoose logs must stay silenced: any mongoose log line fails the test.
include(Catch)
catch_discover_tests(all_tests PROPERTIES
  TIMEOUT 120
  FAIL_REGULAR_EXPRESSION "mongoose.c:"
)

show_build_target_properties(all_tests)

endif() # BUILD_TESTING

#-------------------------------------------------------------------
# Build Target: benchmarks                              (executable)
#-------------------------------------------------------------------
# Benchmarks are a separate executable.
# They never run as part of the normal test suite.
# (Catch2 BENCHMARK cases are slow by design).

if(BUILD_BENCHMARKS)

add_executable(benchmarks
  tests/benchmark/test_scheduler_bench.cpp
  tests/benchmark/test_queue_bench.cpp
  tests/benchmark/test_storage_bench.cpp
  tests/benchmark/test_detection_bench.cpp
  tests/benchmark/test_render_bench.cpp
  tests/benchmark/test_history_bench.cpp
  tests/benchmark/test_checker_bench.cpp
  tests/benchmark/test_oidc_bench.cpp
)

target_link_libraries(benchmarks
  PRIVATE
    pinghq_core
    Catch2::Catch2WithMain
)

apply_compiler_flags(benchmarks)

show_build_target_properties(benchmarks)

endif() # BUILD_BENCHMARKS

#-------------------------------------------------------------------
# Fuzzing targets                             (optional, Clang only)
#-------------------------------------------------------------------
# Not part of the normal build or the test suite. See tests/fuzz/README.md.

if(BUILD_FUZZERS)
  add_subdirectory(tests/fuzz)
endif()

#-------------------------------------------------------------------
# Display Feature Summary
#-------------------------------------------------------------------

feature_summary(
  WHAT ALL
  DESCRIPTION "[Build Summary]\n"
  FATAL_ON_MISSING_REQUIRED_PACKAGES
)

#-------------------------------------------------------------------
# Install
#-------------------------------------------------------------------

install(TARGETS pinghq RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES config.example.json DESTINATION ${CMAKE_INSTALL_DATADIR}/pinghq)
install(FILES
    deploy/Caddyfile
    deploy/docker-compose.yml
    deploy/.env.example
  DESTINATION ${CMAKE_INSTALL_DATADIR}/pinghq/deploy
)
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DOCDIR})
