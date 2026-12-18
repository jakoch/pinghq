# SPDX-FileCopyrightText: 2021-2026 Jens A. Koch
# SPDX-License-Identifier: MIT

#===================================================================
# SetupCompiler.cmake
#===================================================================
#
# Reusable compiler and linker configuration for CMake projects.
#
# The module is self-contained and can be copied into another project's
# cmake/ directory. It never touches the global CMAKE_*_FLAGS. Instead it
# attaches flags to targets:
#
#   * configure_project_options() puts project-wide options on an
#     INTERFACE target.
#   * apply_compiler_flags() applies compiler-, linker- and build-type
#     specific flags to one or more real targets.
#
# Every flag is probed with check_cxx_compiler_flag() or
# check_linker_flag() first and only added when the toolchain supports
# it. The same file therefore works with GCC, Clang, AppleClang, ClangCL
# and MSVC without hard-coding compiler versions.
#
# Requires CMake 3.20+ and must be included after project(), because the
# feature checks need an initialized compiler.
#
#-------------------------------------------------------------------
# Usage
#-------------------------------------------------------------------
#
#   list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
#   project(my_app LANGUAGES CXX)
#   include(SetupCompiler)
#
#   # Options shared by every target.
#   add_library(my_app_options INTERFACE)
#   configure_project_options(my_app_options)
#
#   add_executable(my_app main.cpp)
#   apply_compiler_flags_to_target(my_app)
#   target_link_libraries(my_app PRIVATE my_app_options)
#
# The C++ standard is a per-target requirement and belongs next to the
# target, not in this module:
#
#   target_compile_features(my_app PRIVATE cxx_std_23)
#
# Do not pass -std=... via target_compile_options: CMake picks the correct
# flag per compiler. CXX_EXTENSIONS is intentionally left at its default
# (gnu++23), because glibc hides POSIX declarations under __STRICT_ANSI__.
#
#-------------------------------------------------------------------
# Features
#-------------------------------------------------------------------
#
# Warnings       BASE_WARNING_FLAGS and EXTENDED_WARNING_FLAGS. Each flag
#                is probed individually; unsupported ones are skipped.
# Hardening      -fstack-protector-strong; PIE (-fPIE/-pie) when the
#                linker supports it; RELRO, -z now, noexecstack and
#                separate-code on Linux.
# Build types    Debug:                    -g2
#                RelWithDebInfo/MinSizeRel: -O2 -g2 (+ thin LTO)
#                Release:                  -O2 -fcf-protection=full
#                                          (+ thin LTO, optional CFI)
# Reproducible   -ffile-prefix-map=<source dir>= (via
#                configure_project_options()).
# Charset        -finput-charset=UTF-8 for GCC/Clang, /utf-8 for MSVC.
# Fortify        _FORTIFY_SOURCE=3 for non-Debug GCC/Clang builds.
# Sanitizers     AddressSanitizer, ThreadSanitizer and
#                UndefinedBehaviorSanitizer (opt-in).
# MSVC           Warning level, /guard:cf, per-config optimization and
#                PDB/LTCG linker flags.
#
#-------------------------------------------------------------------
# Options (cache variables)
#-------------------------------------------------------------------
#
#   ENABLE_CFI          Clang CFI in optimized builds; requires LTO.   OFF
#   SANITIZE_ADDRESS    -fsanitize=address or /fsanitize=address.      OFF
#   SANITIZE_THREAD     -fsanitize=thread.                              OFF
#   SANITIZE_UNDEFINED  -fsanitize=undefined.                           OFF
#
# ASan and TSan cannot be combined, TSan and UBSan cannot be combined,
# and MSVC only supports ASan. Select them from presets or with -D...
#
#-------------------------------------------------------------------
# Public functions
#-------------------------------------------------------------------
#
#   configure_project_options(<interface_target>)
#       Adds shared definitions and options (charset, fortify,
#       reproducible build) to an INTERFACE target. Link that target
#       from every target that should inherit them.
#
#   apply_compiler_flags(<target>...)
#       Applies warnings, hardening, build-type and sanitizer flags to
#       the given targets. Accepts a single target or a list.
#
#   apply_compiler_flags_to_target(<target>)
#       Convenience wrapper around apply_compiler_flags().
#
#   add_reproducible_build_flags(<target>)
#       Adds -ffile-prefix-map when supported. Already called by
#       configure_project_options().
#
#===================================================================
# Compiler Setup
#===================================================================
#
# This setup script provides Project-wide options shared by every target.
# They can be attached to an INTERFACE target instead of the global CMAKE_CXX_FLAGS,
# so each target links them explicitly
# (see configure_project_options in SetupCompiler.cmake).
#
# Usage example:
# add_library(my_lib_options INTERFACE)
# configure_project_options(my_lib_options)

#-------------------------------------------------------------------
# Define C++ Standard to use
#-------------------------------------------------------------------

message(STATUS "Using Compiler: ${CMAKE_CXX_COMPILER_ID}")

# CXX_EXTENSIONS OFF would switch gnu++23 to strict c++23; it is left alone
# because glibc hides POSIX declarations under __STRICT_ANSI__ and could break the build.

# The C++ standard is a per-target requirement, declared where the targets are
# defined with target_compile_features(... cxx_std_23) (see CMakeLists.txt).
# Do not set it globally here, and do not pass -std=... via
# target_compile_options: CMake picks the correct flag per compiler.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Include CMake's compiler flag checking module
include(CheckCXXCompilerFlag)
include(CheckLinkerFlag)
include(CheckIPOSupported)
include(CheckPIESupported)

# Determines CMAKE_<LANG>_LINK_PIE_SUPPORTED for the hardening flags below.
check_pie_supported()

# LTO/IPO is only used if the toolchain actually supports it.
check_ipo_supported(RESULT PINGHQ_IPO_SUPPORTED OUTPUT PINGHQ_IPO_ERROR LANGUAGES CXX)
if(NOT PINGHQ_IPO_SUPPORTED)
  message(STATUS "IPO/LTO is not supported by this toolchain: ${PINGHQ_IPO_ERROR}")
endif()

option(ENABLE_CFI "Enable Clang Control Flow Integrity in optimized builds (requires LTO)" OFF)

# Sanitizers are opt-in: the presets (or -DSANITIZE_*=ON) select them.
option(SANITIZE_ADDRESS "Instrument with AddressSanitizer" OFF)
option(SANITIZE_THREAD "Instrument with ThreadSanitizer" OFF)
option(SANITIZE_UNDEFINED "Instrument with UndefinedBehaviorSanitizer" OFF)

if(SANITIZE_ADDRESS AND SANITIZE_THREAD)
  message(FATAL_ERROR "SANITIZE_ADDRESS and SANITIZE_THREAD cannot be combined.")
endif()
if(SANITIZE_THREAD AND SANITIZE_UNDEFINED)
  message(FATAL_ERROR "SANITIZE_THREAD cannot be combined with SANITIZE_UNDEFINED.")
endif()
if(MSVC AND (SANITIZE_THREAD OR SANITIZE_UNDEFINED))
  message(FATAL_ERROR "ThreadSanitizer and UndefinedBehaviorSanitizer are not supported by MSVC.")
endif()

#===================================================================
# Helper Functions
#===================================================================

# Check if a C++ compiler flag is supported and cache the result
function(check_cxx_compiler_flag_cached flag var)
  string(MAKE_C_IDENTIFIER "${flag}" flag_id)
  set(cache_var "HAVE_CXX_FLAG_${flag_id}")
  if(DEFINED ${cache_var})
    set(${var} ${${cache_var}} PARENT_SCOPE)
  else()
    check_cxx_compiler_flag("${flag}" ${cache_var})
    set(${var} ${${cache_var}} PARENT_SCOPE)
  endif()
endfunction()

# Check if a linker flag is supported and cache the result
function(check_linker_flag_cached flag var)
  string(MAKE_C_IDENTIFIER "${flag}" flag_id)
  set(cache_var "HAVE_LINK_FLAG_${flag_id}")
  if(DEFINED ${cache_var})
    set(${var} ${${cache_var}} PARENT_SCOPE)
  else()
    check_linker_flag(CXX "${flag}" ${cache_var})
    set(${var} ${${cache_var}} PARENT_SCOPE)
  endif()
endfunction()

# Add compile flag(s) to targets if supported by the compiler
# Accepts either a single flag or a list of flags
function(add_compile_flags_if_supported flags targets)
  foreach(flag ${flags})
    check_cxx_compiler_flag_cached("${flag}" supported)
    if(supported)
      foreach(target ${targets})
        target_compile_options(${target} PRIVATE "${flag}")
      endforeach()
    else()
      # Optional: warn about unsupported flag
      # message(STATUS "Compile flag not supported: ${flag}")
    endif()
  endforeach()
endfunction()

# Add linker flag(s) to targets if supported
# Accepts either a single flag or a list of flags
function(add_link_flags_if_supported flags targets)
  foreach(flag ${flags})
    check_linker_flag_cached("${flag}" supported)
    if(supported)
      foreach(target ${targets})
        target_link_options(${target} PRIVATE "${flag}")
      endforeach()
    else()
      # Optional: warn about unsupported flag
      # message(STATUS "Link flag not supported: ${flag}")
    endif()
  endforeach()
endfunction()

#===================================================================
# Flag Definitions
#===================================================================

# Base warning flags (high value, low false positives)
set(BASE_WARNING_FLAGS
  -Wall
  -Wextra
  -Wpedantic
  -Wconversion
  -Wsign-conversion
  -Wshadow
  -Wnon-virtual-dtor
  -Woverloaded-virtual
  -Wold-style-cast
  -Wdeprecated
  -Wdeprecated-declarations
  -Wnull-dereference
  -Wdouble-promotion
  -Wformat=2
  -Wformat-security
  -Wimplicit-fallthrough
  -Wunused-variable
  -Wunused-function
  -Wunused-but-set-parameter
  -Wno-unused-parameter
)

# Extended quality flags (stricter, may need tuning per project)
set(EXTENDED_WARNING_FLAGS
  -Wcall-to-pure-virtual-from-ctor-dtor
  -Wcast-align
  -Wdangling
  -Wdeprecated-register
  -Wexit-time-destructors
  -Wfloat-equal
  -Wglobal-constructors
  -Wmismatched-new-delete
  -Wmismatched-return-types
  -Wmissing-declarations
  -Wsuggest-destructor-override
  -Wsuggest-override
  -Wundef
  -Wunreachable-code-aggressive
)

# Hardening compile flags
set(HARDENING_COMPILE_FLAGS
  -fstack-protector-strong
)

# Position-independent executables (only when the linker supports PIE).
set(HARDENING_PIE_COMPILE_FLAGS
  -fPIE
)

set(HARDENING_PIE_LINK_FLAGS
  -pie
)

# Hardening linker flags (Linux only)
set(HARDENING_LINK_FLAGS
  -Wl,-z,relro
  -Wl,-z,now
  -Wl,-z,noexecstack
  -Wl,-z,separate-code
)

#===================================================================
# Flags for Release
#===================================================================

set(RELEASE_COMPILE_FLAGS
  -O2
  -fcf-protection=full
)

set(RELEASE_LINK_FLAGS
  -fcf-protection=full
)

#===================================================================
# Flags for RelWithDebInfo
#===================================================================

set(RELWITHDEBINFO_COMPILE_FLAGS
  -O2
  -g2
)

#===================================================================
# Flags for Debug
#===================================================================

set(DEBUG_COMPILE_FLAGS
  -g2
)

#===================================================================
# Flags for Clang
#===================================================================

# Clang 22's -Wpedantic classifies C++23 use of __COUNTER__ (used by
# Catch2's TEST_CASE/REQUIRE macros) as a C2y extension. With
# warnings-as-error that breaks the test harness, so suppress just
# that diagnostic. GCC does not know this flag, hence the Clang guard.
set(CLANG_COMPILE_FLAGS
  -Wno-c2y-extensions
)

#===================================================================
# Flags for MSVC
#===================================================================

set(MSVC_COMPILE_FLAGS
  /nologo
  /EHsc
  /FC
  /permissive-
  /utf-8
  /guard:cf
  /W4
  /w44265
  /w44061
  /w44062
  /w45038
)

set(MSVC_DEBUG_FLAGS
  /Zi
  /Ob0
  /Od
)

set(MSVC_RELEASE_FLAGS
  /O2
  /Ob3
  /GL
  /DNDEBUG
  /Zi
)

set(MSVC_RELWITHDEBINFO_FLAGS
  /Zi
  /O2
  /Ob3
  /GL
  /DNDEBUG
)

set(MSVC_LINK_FLAGS
  /machine:x64
  /nologo
  /INCREMENTAL:NO
)

set(MSVC_RELEASE_LINK_FLAGS
  /LTCG
)

set(MSVC_DEBUG_LINK_FLAGS
  /debug
)

set(MSVC_RELWITHDEBINFO_LINK_FLAGS
  /LTCG
  /debug
)

#===================================================================
# Platform-Specific Base Configuration
#===================================================================

if(WIN32)
  if(MSVC)
    message(STATUS "[INFO] BUILD_SHARED_LIBS -> '${BUILD_SHARED_LIBS}'.")
    # The MSVC runtime library is derived from the vcpkg triplet in SetupVcpkg.cmake.
  endif()
else()
  # Unix-like systems (Linux, macOS, etc.)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(STATUS "Using Clang ${CMAKE_CXX_COMPILER_VERSION} with default C++ standard library")
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    message(STATUS "Using GCC ${CMAKE_CXX_COMPILER_VERSION} with libstdc++")
  endif()
endif()

#===================================================================
# Public Function: Configure Project-Wide Options
#===================================================================

# Adds the definitions/options shared by every target to an INTERFACE target
# (pinghq_options in CMakeLists.txt) instead of mutating the global
# CMAKE_CXX_FLAGS / CMAKE_*_LINKER_FLAGS.
function(configure_project_options target)
  if(WIN32 AND MSVC)
    target_compile_options(${target} INTERFACE /utf-8)
    target_compile_definitions(${target} INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # UTF-8 input charset.
    target_compile_options(${target} INTERFACE -finput-charset=UTF-8)
    # _FORTIFY_SOURCE needs optimization, so skip unoptimized (Debug) builds.
    target_compile_definitions(${target} INTERFACE $<$<NOT:$<CONFIG:Debug>>:_FORTIFY_SOURCE=3>)
    if(APPLE)
      target_compile_options(${target} INTERFACE -stdlib=libc++)
      target_link_options(${target} INTERFACE -stdlib=libc++)
    endif()
  endif()

  add_reproducible_build_flags(${target})
endfunction()

#===================================================================
# Public Function: Apply Flags to Targets
#===================================================================

# Apply all configured compiler/linker flags to a list of targets
function(apply_compiler_flags targets)
  if(NOT targets)
    message(WARNING "apply_compiler_flags called with empty target list")
    return()
  endif()

  if(WIN32 AND MSVC)
    # MSVC: apply flags per-target
    add_compile_flags_if_supported("${MSVC_COMPILE_FLAGS}" "${targets}")

    # Build-type specific MSVC flags
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
      add_compile_flags_if_supported("${MSVC_RELEASE_FLAGS}" "${targets}")
      add_link_flags_if_supported("${MSVC_RELEASE_LINK_FLAGS}" "${targets}")
    elseif(CMAKE_BUILD_TYPE MATCHES "RelWithDebInfo|MinSizeRel")
      add_compile_flags_if_supported("${MSVC_RELWITHDEBINFO_FLAGS}" "${targets}")
      add_link_flags_if_supported("${MSVC_RELWITHDEBINFO_LINK_FLAGS}" "${targets}")
    else()  # Debug
      add_compile_flags_if_supported("${MSVC_DEBUG_FLAGS}" "${targets}")
      add_link_flags_if_supported("${MSVC_DEBUG_LINK_FLAGS}" "${targets}")
    endif()

    # Common MSVC linker flags
    add_link_flags_if_supported("${MSVC_LINK_FLAGS}" "${targets}")

    # MSVC only ships AddressSanitizer (TSan/UBSan are rejected above).
    if(SANITIZE_ADDRESS)
      foreach(target ${targets})
        target_compile_options(${target} PRIVATE /fsanitize=address)
        target_link_options(${target} PRIVATE /fsanitize=address)
      endforeach()
    endif()

  else()
    # GCC/Clang: apply flags per-target
    add_compile_flags_if_supported("${BASE_WARNING_FLAGS}" "${targets}")
    add_compile_flags_if_supported("${EXTENDED_WARNING_FLAGS}" "${targets}")
    add_compile_flags_if_supported("${HARDENING_COMPILE_FLAGS}" "${targets}")
    if(CMAKE_CXX_LINK_PIE_SUPPORTED)
      add_compile_flags_if_supported("${HARDENING_PIE_COMPILE_FLAGS}" "${targets}")
      add_link_flags_if_supported("${HARDENING_PIE_LINK_FLAGS}" "${targets}")
    endif()
    add_link_flags_if_supported("${HARDENING_LINK_FLAGS}" "${targets}")

    # Clang-specific flags
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      add_compile_flags_if_supported("${CLANG_COMPILE_FLAGS}" "${targets}")
    endif()

    # Build-type specific flags
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
      add_compile_flags_if_supported("${RELEASE_COMPILE_FLAGS}" "${targets}")
      add_link_flags_if_supported("${RELEASE_LINK_FLAGS}" "${targets}")

      if(PINGHQ_IPO_SUPPORTED)
        add_compile_flags_if_supported("-flto=thin" "${targets}")
        add_link_flags_if_supported("-flto=thin" "${targets}")
      endif()

      # Clang CFI requires LTO and is opt-in: it is easy to trip over
      # missing visibility settings or unsupported runtime combinations.
      if(ENABLE_CFI AND PINGHQ_IPO_SUPPORTED AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_flags_if_supported("-fsanitize=cfi" "${targets}")
        add_link_flags_if_supported("-fsanitize=cfi" "${targets}")
      endif()

    elseif(CMAKE_BUILD_TYPE MATCHES "RelWithDebInfo|MinSizeRel")
      add_compile_flags_if_supported("${RELWITHDEBINFO_COMPILE_FLAGS}" "${targets}")

      if(PINGHQ_IPO_SUPPORTED)
        add_compile_flags_if_supported("-flto=thin" "${targets}")
        add_link_flags_if_supported("-flto=thin" "${targets}")
      endif()

    else()  # Debug
      add_compile_flags_if_supported("${DEBUG_COMPILE_FLAGS}" "${targets}")
    endif()

    # Sanitizers are opt-in (SANITIZE_ADDRESS/THREAD/UNDEFINED). The compiler
    # is already known to be GCC or Clang here, so the flags are added directly:
    # check_cxx_compiler_flag() would test them without the matching link flag.
    if(SANITIZE_ADDRESS)
      foreach(target ${targets})
        target_compile_options(${target} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address)
      endforeach()
    endif()
    if(SANITIZE_THREAD)
      foreach(target ${targets})
        target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=thread)
      endforeach()
    endif()
    if(SANITIZE_UNDEFINED)
      foreach(target ${targets})
        target_compile_options(${target} PRIVATE -fsanitize=undefined)
        target_link_options(${target} PRIVATE -fsanitize=undefined)
      endforeach()
    endif()
  endif()
endfunction()

# Apply flags to a single target (convenience wrapper)
function(apply_compiler_flags_to_target target)
  apply_compiler_flags("${target}")
endfunction()

#===================================================================
# Reproducible Build Support
#===================================================================

# Add reproducible build flags to target (GCC/Clang only)
function(add_reproducible_build_flags target)
  if((CMAKE_CXX_COMPILER_ID STREQUAL "GNU") OR (CMAKE_CXX_COMPILER_ID MATCHES "Clang"))
    get_target_property(target_type ${target} TYPE)
    set(scope PRIVATE)
    if(target_type STREQUAL "INTERFACE_LIBRARY")
      set(scope INTERFACE)
    endif()
    check_cxx_compiler_flag_cached("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=" reproducible_flag_supported)
    if(reproducible_flag_supported)
      target_compile_options(${target} ${scope} "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=")
    endif()
  endif()
endfunction()
