cmake_minimum_required(VERSION 3.16)
project(machxl_native VERSION 1.0 LANGUAGES C CXX)
include(GNUInstallDirs)

# Another project can build the programs with add_subdirectory(). It then
# gets the machxl and machfitr targets only: no install rules, tests or
# format targets unless it asks for them.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(MACHXL_TOP_LEVEL ON)
else()
  set(MACHXL_TOP_LEVEL OFF)
endif()
option(MACHXL_INSTALL "Install machxl and machfitr" ${MACHXL_TOP_LEVEL})
option(MACHXL_TESTS "Build the tests" ${MACHXL_TOP_LEVEL})

# Version and release date of the program, printed by --version and at the
# top of every report. A version tag (vX.Y) in the checked-out history wins
# over the project version above. The date is that of the last commit, or of
# the build when the sources are not a git checkout. Both are read when CMake
# configures the build.
set(MACHXL_VERSION "${PROJECT_VERSION}")
string(TIMESTAMP MACHXL_SOURCE_DATE "%Y-%m-%d" UTC)
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  execute_process(COMMAND ${GIT_EXECUTABLE} describe --tags --match "v[0-9]*" --abbrev=0
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} RESULT_VARIABLE MACHXL_GIT_TAG_RESULT
    OUTPUT_VARIABLE MACHXL_GIT_TAG OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(MACHXL_GIT_TAG_RESULT EQUAL 0 AND MACHXL_GIT_TAG MATCHES "^v([0-9].*)$")
    set(MACHXL_VERSION "${CMAKE_MATCH_1}")
  endif()
  execute_process(COMMAND ${GIT_EXECUTABLE} log -1 --format=%cs
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} RESULT_VARIABLE MACHXL_GIT_DATE_RESULT
    OUTPUT_VARIABLE MACHXL_GIT_DATE OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(MACHXL_GIT_DATE_RESULT EQUAL 0 AND MACHXL_GIT_DATE MATCHES "^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]$")
    set(MACHXL_SOURCE_DATE "${MACHXL_GIT_DATE}")
  endif()
endif()
string(REGEX MATCH "^([0-9][0-9])([0-9][0-9])-0?([0-9]+)-0?([0-9]+)$" MACHXL_DATE_PARTS "${MACHXL_SOURCE_DATE}")
set(MACHXL_RELEASE_DATE "${CMAKE_MATCH_3}-${CMAKE_MATCH_4}-${CMAKE_MATCH_2}")
set(MACHXL_RELEASE_YEAR "${CMAKE_MATCH_1}${CMAKE_MATCH_2}")
configure_file(src/machxl_version.hpp.in generated/machxl_version.hpp @ONLY)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_program(MACHXL_CLANG_FORMAT NAMES clang-format
  HINTS /opt/homebrew/opt/llvm/bin
        /Library/Developer/CommandLineTools/usr/bin)
if(MACHXL_CLANG_FORMAT AND MACHXL_TOP_LEVEL)
  file(GLOB MACHXL_FORMAT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp")
  add_custom_target(format
    COMMAND ${MACHXL_CLANG_FORMAT} -i ${MACHXL_FORMAT_SOURCES}
    COMMENT "Formatting MachXL source files")
  add_custom_target(format-check
    COMMAND ${MACHXL_CLANG_FORMAT} --dry-run --Werror ${MACHXL_FORMAT_SOURCES}
    COMMENT "Checking MachXL source formatting")
endif()

add_subdirectory(third_party/espresso)
add_library(machxl_frontend src/logic.cpp src/frontend.cpp src/jedec.cpp src/signature.cpp src/simulator.cpp src/simulation_reports.cpp src/simulation_placement.cpp src/settings.cpp src/synthesis.cpp src/fitter_legacy_failure_report.cpp src/fitter_failure_report.cpp src/power_reports.cpp src/fitter_report_data.cpp src/fitter_reports.cpp src/fitter_place_report.cpp src/timing_report.cpp
  src/device_mach111.cpp src/device_mach5.cpp src/fitter.cpp src/fitter_metadata.cpp src/fitter_budget.cpp src/pla_text.cpp src/pla_input.cpp src/fitter_route.cpp src/fitter_inputs.cpp src/fitter_order.cpp
  src/fitter_partition.cpp src/fitter_place.cpp src/device_family.cpp src/fitter_family.cpp src/fitter_family_place.cpp src/fitter_modern_place.cpp src/fitter_modern.cpp src/fitter_mach5.cpp src/fitter_mach5_simulation.cpp src/fitter_mach5_alloc.cpp src/fitter_mach5_route.cpp src/fitter_mach5_place.cpp src/fitter_mach5_report.cpp src/fitter_mach5_place_report.cpp src/fitter_mach5_timing_report.cpp
  src/optimizer.cpp src/optimizer_bridge.c
  src/lc4k_design.cpp src/lc4k_timing.cpp src/lc4k_netlist.cpp src/fitter_lc4k.cpp src/lc4k/lc4k_dev.c src/lc4k/lc4k_tables.c)
target_link_libraries(machxl_frontend PRIVATE machxl_espresso)
target_include_directories(machxl_frontend PUBLIC src ${CMAKE_CURRENT_BINARY_DIR}/generated)
if(MSVC)
  target_compile_options(machxl_frontend PRIVATE /W3 /bigobj /utf-8 $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
  target_compile_definitions(machxl_frontend PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
  target_compile_options(machxl_frontend PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(machxl src/main.cpp)
target_link_libraries(machxl PRIVATE machxl_frontend)
# The same program under MACHFITR's name takes MACHFITR's command line.
add_executable(machfitr src/main.cpp)
target_link_libraries(machfitr PRIVATE machxl_frontend)
# The cell library of the Verilog netlists of ispMACH 4000 fits.
set(MACHXL_LC4K_CELLS "${CMAKE_CURRENT_SOURCE_DIR}/src/lc4k_cells.v" CACHE INTERNAL "")
if(MACHXL_INSTALL)
  install(TARGETS machxl machfitr RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES ${MACHXL_LC4K_CELLS} DESTINATION ${CMAKE_INSTALL_DATADIR}/machxl/verilog)
  install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/machxl)
  install(FILES third_party/espresso/COPYRIGHT
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/machxl
    RENAME espresso-COPYRIGHT)
  install(FILES third_party/re4k/LICENSE-MIT.txt
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/machxl
    RENAME re4k-LICENSE-MIT.txt)
endif()
if(MACHXL_TESTS)
  include(CTest)
endif()
if(MACHXL_TESTS AND BUILD_TESTING)
  add_executable(espresso_set_test tests/espresso_set_test.c)
  target_link_libraries(espresso_set_test PRIVATE machxl_espresso)
  add_test(NAME espresso_packed_sets COMMAND espresso_set_test)
  add_executable(espresso_lifetime_test tests/espresso_lifetime_test.c)
  target_link_libraries(espresso_lifetime_test PRIVATE machxl_espresso)
  add_test(NAME espresso_lifetimes_and_readers COMMAND espresso_lifetime_test)
  add_executable(logic_test tests/logic_test.cpp)
  target_link_libraries(logic_test PRIVATE machxl_frontend)
  add_test(NAME boolean_logic COMMAND logic_test)
  add_executable(frontend_test tests/frontend_test.cpp)
  target_link_libraries(frontend_test PRIVATE machxl_frontend)
  add_test(NAME frontend COMMAND frontend_test)
  add_executable(jedec_test tests/jedec_test.cpp)
  target_link_libraries(jedec_test PRIVATE machxl_frontend)
  add_test(NAME jedec_writer COMMAND jedec_test)
  add_executable(settings_test tests/settings_test.cpp)
  target_link_libraries(settings_test PRIVATE machxl_frontend)
  add_test(NAME settings COMMAND settings_test)
  add_executable(fitter_device_test tests/fitter_device_test.cpp)
  target_link_libraries(fitter_device_test PRIVATE machxl_frontend)
  add_test(NAME mach111_physical_codec COMMAND fitter_device_test)
  add_executable(lc4k_check tests/lc4k_check.cpp)
  target_link_libraries(lc4k_check PRIVATE machxl_frontend)
  add_executable(mach5_device_test tests/mach5_device_test.cpp)
  target_link_libraries(mach5_device_test PRIVATE machxl_frontend)
  add_test(NAME mach5_device_layout COMMAND mach5_device_test)
  add_executable(mach5_codec_test tests/mach5_codec_test.cpp)
  target_link_libraries(mach5_codec_test PRIVATE machxl_frontend)
  add_test(NAME mach5_physical_codec COMMAND mach5_codec_test)
  add_executable(mach5_alloc_test tests/mach5_alloc_test.cpp)
  target_link_libraries(mach5_alloc_test PRIVATE machxl_frontend)
  add_test(NAME mach5_block_allocation COMMAND mach5_alloc_test)
  add_executable(mach5_route_test tests/mach5_route_test.cpp)
  target_link_libraries(mach5_route_test PRIVATE machxl_frontend)
  add_test(NAME mach5_router COMMAND mach5_route_test)
  add_executable(mach5_place_test tests/mach5_place_test.cpp)
  target_link_libraries(mach5_place_test PRIVATE machxl_frontend)
  add_test(NAME mach5_placer COMMAND mach5_place_test)
  add_executable(fitter_route_test tests/fitter_route_test.cpp)
  target_link_libraries(fitter_route_test PRIVATE machxl_frontend)
  add_test(NAME ordered_csm_router COMMAND fitter_route_test)
  add_executable(fitter_budget_test tests/fitter_budget_test.cpp)
  target_link_libraries(fitter_budget_test PRIVATE machxl_frontend)
  add_test(NAME fitting_runtime_budget COMMAND fitter_budget_test)
  add_executable(pla_text_test tests/pla_text_test.cpp)
  target_link_libraries(pla_text_test PRIVATE machxl_frontend)
  add_test(NAME pla_text_parser COMMAND pla_text_test)
  add_executable(fitter_inputs_test tests/fitter_inputs_test.cpp)
  target_link_libraries(fitter_inputs_test PRIVATE machxl_frontend)
  add_test(NAME original_input_pin_retries COMMAND fitter_inputs_test)
  add_executable(fitter_order_test tests/fitter_order_test.cpp)
  target_link_libraries(fitter_order_test PRIVATE machxl_frontend)
  add_test(NAME original_fitter_order COMMAND fitter_order_test)
  add_executable(fitter_partition_test tests/fitter_partition_test.cpp)
  target_link_libraries(fitter_partition_test PRIVATE machxl_frontend)
  add_test(NAME original_fitter_partition COMMAND fitter_partition_test)
  add_executable(fitter_legacy_failure_report_test tests/fitter_legacy_failure_report_test.cpp)
  target_link_libraries(fitter_legacy_failure_report_test PRIVATE machxl_frontend)
  add_test(NAME legacy_failure_metadata COMMAND fitter_legacy_failure_report_test)
  add_executable(power_reports_test tests/power_reports_test.cpp)
  target_link_libraries(power_reports_test PRIVATE machxl_frontend)
  add_test(NAME native_power_reports COMMAND power_reports_test)
  add_executable(fitter_place_test tests/fitter_place_test.cpp)
  target_link_libraries(fitter_place_test PRIVATE machxl_frontend)
  add_test(NAME original_fitter_placement COMMAND fitter_place_test)
  add_executable(fitter_modern_place_test tests/fitter_modern_place_test.cpp)
  target_link_libraries(fitter_modern_place_test PRIVATE machxl_frontend)
  add_test(NAME original_modern_placement COMMAND fitter_modern_place_test)
  add_executable(device_family_test tests/device_family_test.cpp)
  target_link_libraries(device_family_test PRIVATE machxl_frontend)
  add_test(NAME device_family_physical_codecs COMMAND device_family_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/device-family-reference)
  add_executable(fitter_family_test tests/fitter_family_test.cpp)
  target_link_libraries(fitter_family_test PRIVATE machxl_frontend)
  add_test(NAME native_family_fitter COMMAND fitter_family_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter-family-reference)
  add_executable(signature_test tests/signature_test.cpp)
  target_link_libraries(signature_test PRIVATE machxl_frontend)
  add_test(NAME original_jtag_signatures COMMAND signature_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/signature-reference)
  add_executable(optimizer_test tests/optimizer_test.cpp)
  target_link_libraries(optimizer_test PRIVATE machxl_frontend)
  add_test(NAME espresso_optimizer COMMAND optimizer_test)
  # Regression assertions must execute in Release builds as well.
  get_property(machxl_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(machxl_test_target IN LISTS machxl_test_targets)
    if(machxl_test_target MATCHES "_test$")
      target_compile_options(${machxl_test_target} PRIVATE -UNDEBUG)
    endif()
  endforeach()
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME espresso_invalid_input
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/espresso_read_errors.py $<TARGET_FILE:espresso_lifetime_test>)
  endif()
  if(Python3_Interpreter_FOUND)
    add_executable(jedec_fixture tests/jedec_fixture.cpp)
    target_link_libraries(jedec_fixture PRIVATE machxl_frontend)
    add_executable(mach5_fixture tests/mach5_fixture.cpp)
    target_link_libraries(mach5_fixture PRIVATE machxl_frontend)
    add_executable(simulator_reference_driver tests/simulator_driver.cpp)
    target_link_libraries(simulator_reference_driver PRIVATE machxl_frontend)
    add_executable(simulation_reports_driver tests/simulation_reports_driver.cpp)
    target_link_libraries(simulation_reports_driver PRIVATE machxl_frontend)
    add_executable(fitter_reports_driver tests/fitter_reports_driver.cpp)
    target_link_libraries(fitter_reports_driver PRIVATE machxl_frontend)
    add_executable(fitter_place_report_driver tests/fitter_place_report_driver.cpp)
    target_link_libraries(fitter_place_report_driver PRIVATE machxl_frontend)
    add_executable(timing_reports_driver tests/timing_reports_driver.cpp)
    target_link_libraries(timing_reports_driver PRIVATE machxl_frontend)
    add_test(NAME original_simulation_vectors
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/simulator_reference.py $<TARGET_FILE:simulator_reference_driver> $<TARGET_FILE:machxl>)
    add_test(NAME original_simulation_relations
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/simulation_relations.py $<TARGET_FILE:machxl>)
    add_test(NAME original_simulation_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/simulation_reports_reference.py $<TARGET_FILE:simulation_reports_driver> $<TARGET_FILE:machxl>)
    add_test(NAME original_fitter_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_reports.py $<TARGET_FILE:fitter_reports_driver> $<TARGET_FILE:machxl>)
    add_test(NAME native_fitter_failure_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_failure_reports.py $<TARGET_FILE:machxl>)
    add_test(NAME original_legacy_failure_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/legacy_failure_reports.py $<TARGET_FILE:machxl>)
    add_test(NAME original_legacy_registered_failure_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/legacy_registered_failure_reports.py $<TARGET_FILE:machxl>)
    add_test(NAME original_legacy_multiblock_failure_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/legacy_multiblock_failure_reports.py $<TARGET_FILE:machxl>)
    add_test(NAME native_partition_failure_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/partition_failure_reports.py $<TARGET_FILE:machxl>)
    add_test(NAME original_power_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/power_reports.py $<TARGET_FILE:machxl> $<TARGET_FILE:power_reports_test>)
    add_test(NAME original_place_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_place_reports_reference.py $<TARGET_FILE:fitter_place_report_driver> $<TARGET_FILE:machxl>)
    add_test(NAME original_fitter_input_auto
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_input_auto.py $<TARGET_FILE:machxl>)
    add_test(NAME original_timing_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/timing_reports.py $<TARGET_FILE:timing_reports_driver> $<TARGET_FILE:machxl>)
    add_test(NAME original_jedec_roundtrip
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/jedec_roundtrip.py $<TARGET_FILE:jedec_fixture>)
    add_test(NAME original_pla_equivalence
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/native_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_corpus_functions
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/frontend_corpus.py $<TARGET_FILE:machxl>)
    add_test(NAME original_blizzard_functions
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/blizzard_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_synthesis_options
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/synthesis_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_language_probes
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/frontend_probes.py $<TARGET_FILE:machxl>)
    add_test(NAME native_fixed_fitter
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME native_automatic_fitter
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/automatic_fitter_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME complete_archive_compatibility
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/archive_compatibility.py $<TARGET_FILE:machxl>)
    add_test(NAME machfitr_pla_input
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/machfitr_pla_reference.py $<TARGET_FILE:machfitr>)
    add_test(NAME machfitr_pla_reads
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/machfitr_pla_reads.py $<TARGET_FILE:machfitr> $<TARGET_FILE:lc4k_check>)
    add_test(NAME lc4k_fitter
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lc4k_fitter.py $<TARGET_FILE:machfitr> $<TARGET_FILE:lc4k_check>)
    add_test(NAME lc4k_timing
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lc4k_timing.py $<TARGET_FILE:machfitr>)
    # Timing simulation of the netlists with Icarus Verilog, where installed.
    add_test(NAME lc4k_verilog
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lc4k_verilog.py $<TARGET_FILE:machfitr>
        ${MACHXL_LC4K_CELLS})
    set_tests_properties(lc4k_verilog PROPERTIES SKIP_RETURN_CODE 77)
    # Local designs and the fuse maps they came with: LC4K_CORPUS and LC4K_JEDCOMPARE.
    add_test(NAME lc4k_corpus
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lc4k_corpus.py $<TARGET_FILE:machfitr> $<TARGET_FILE:lc4k_check>)
    set_tests_properties(lc4k_corpus PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME machfitr_keeps_jedec
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/machfitr_keeps_jedec.py $<TARGET_FILE:machfitr>)
    add_test(NAME lattice_m4_packages
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/lattice_m4_reference.py $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_jedec_roundtrip
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_reference.py $<TARGET_FILE:mach5_fixture>)
    add_test(NAME mach5_placed_fit
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_placed_fit.py $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_allocated_fit
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_alloc_fit.py $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_routed_fit
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_routed_fit.py $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_automatic_fit
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_auto_fit.py $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_source_fit
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_source_fit.py $<TARGET_FILE:machxl>)
    add_test(NAME mach5_fitter_report
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_report.py $<TARGET_FILE:machfitr>
              $<TARGET_FILE:machxl>)
    add_test(NAME mach5_place_timing_reports
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_place_report.py $<TARGET_FILE:machfitr>
              $<TARGET_FILE:machxl>)
    add_test(NAME mach5_simulation
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_simulation.py $<TARGET_FILE:machxl>
              $<TARGET_FILE:machfitr>)
    add_test(NAME mach5_logic_check
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5_logic.py
              --fixtures ${CMAKE_CURRENT_SOURCE_DIR}/tests/mach5-reference)
    add_test(NAME native_modern_fitter
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_blizzard_helpers
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/blizzard_helpers.py $<TARGET_FILE:machxl>)
    add_test(NAME original_reserved_names
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/frontend_reserved.py $<TARGET_FILE:machxl>)
    add_test(NAME original_xor_descriptor_compatibility
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_xor_descriptor.py $<TARGET_FILE:machxl>)
    add_test(NAME original_settings_compatibility
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/settings_compatibility.py $<TARGET_FILE:machxl>)
    add_test(NAME original_fitting_settings
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitting-settings-reference)
    add_test(NAME original_legacy_fitting_options
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter-legacy-options-reference)
    add_test(NAME original_family_stress
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter-family-stress-reference)
    add_test(NAME reference_file_validation
      COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -p test_*.py)
    set_tests_properties(reference_file_validation PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME original_simulation_placement
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/simulation_placement_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_state_defaults
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl>)
    add_test(NAME original_equation_copies
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/equation-copy-reference)
    add_test(NAME original_fixed_output_pairs
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixed-pair-reference)
    add_test(NAME original_input_pair_equations
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/input-pair-equation-reference)
    add_test(NAME original_input_pair_equation_fits
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/input-pair-fit-reference)
    add_test(NAME original_declared_locations
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/declared-location-reference)
    add_test(NAME original_clock_data_inputs
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/clock-data-input-reference)
    add_test(NAME original_global_node
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/global-node-reference)
    add_test(NAME reference_device_coverage
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/device-coverage-reference)
    add_test(NAME reference_larger_designs
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/larger-design-reference)
    add_test(NAME reference_output_pair_controls
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/output-pair-control-reference)
    add_test(NAME reference_set_reset_overlap
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/modern_fitter_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/set-reset-overlap-reference)
    add_test(NAME original_header_text
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/state_default_reference.py $<TARGET_FILE:machxl> ${CMAKE_CURRENT_SOURCE_DIR}/tests/header-text-reference)
    add_test(NAME native_input_robustness
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/input_robustness.py $<TARGET_FILE:machxl>)
    add_test(NAME original_fitter_rejections
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/fitter_rejections.py $<TARGET_FILE:machxl>)
    add_test(NAME original_saved_placement
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/placement_reference.py $<TARGET_FILE:machxl>)
  endif()
endif()
