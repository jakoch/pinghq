# libFuzzer targets for the input-parsing public API.
#
# Only built with BUILD_FUZZERS=ON, normally through the
# clang22-x64-linux-fuzz preset. See README.md.

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "BUILD_FUZZERS requires Clang: libFuzzer ships with the Clang runtime.")
endif()

# Instrument the library (and everything linking it) for SanitizerCoverage and
# AddressSanitizer. `fuzzer-no-link` adds coverage without the libFuzzer main;
# each fuzz target below links the real runtime with `-fsanitize=fuzzer`.
target_compile_options(pinghq_core PUBLIC
  -fsanitize=fuzzer-no-link,address
  -fno-omit-frame-pointer
  -g
)
target_link_options(pinghq_core PUBLIC -fsanitize=address)

set(PINGHQ_FUZZ_TARGETS
  fuzz_config
  fuzz_config_form
  fuzz_base64url
  fuzz_timestamp
  fuzz_id_token
  fuzz_cli
)

foreach(target IN LISTS PINGHQ_FUZZ_TARGETS)
  add_executable(${target} ${target}.cpp)
  target_link_libraries(${target} PRIVATE pinghq_core)
  target_compile_features(${target} PRIVATE cxx_std_23)
  target_compile_options(${target} PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer -g)
  target_link_options(${target} PRIVATE -fsanitize=fuzzer,address)
  # Fuzzers are run manually: no ctest entries, no default corpus run.
endforeach()

# cli.cpp is not part of pinghq_core: the app and the unit tests compile it.
target_sources(fuzz_cli PRIVATE ${PROJECT_SOURCE_DIR}/src/app/cli.cpp)
