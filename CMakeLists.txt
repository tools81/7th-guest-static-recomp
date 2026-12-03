cmake_minimum_required(VERSION 3.19)
project(cdi_recomp VERSION 1.0.0 LANGUAGES C RC)

# GitHub repository the game checks for new releases (owner/name; empty: no check)
set(UPDATE_REPO "tools81/7th-guest-static-recomp" CACHE STRING "GitHub owner/repo for update checks")

# static C runtime: the program needs no Visual C++ redistributable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_C_STANDARD 11)

# executable name comes from game.json ("exe_name")
file(READ ${CMAKE_SOURCE_DIR}/game.json GAME_JSON)
string(JSON GAME_EXE ERROR_VARIABLE json_err GET ${GAME_JSON} exe_name)
if(json_err)
  set(GAME_EXE cdigame)
endif()

file(GLOB GEN_SOURCES ${CMAKE_SOURCE_DIR}/gen/*.c)
file(GLOB RT_SOURCES ${CMAKE_SOURCE_DIR}/runtime/*.c)

add_executable(game ${RT_SOURCES} ${GEN_SOURCES} ${CMAKE_SOURCE_DIR}/runtime/version.rc)
set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/version.rc PROPERTIES COMPILE_DEFINITIONS
  "APP_VERSION_MAJOR=${PROJECT_VERSION_MAJOR};APP_VERSION_MINOR=${PROJECT_VERSION_MINOR};APP_VERSION_PATCH=${PROJECT_VERSION_PATCH};APP_VERSION_STR=\"${PROJECT_VERSION}\"")
set_target_properties(game PROPERTIES OUTPUT_NAME ${GAME_EXE})
target_include_directories(game PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${CMAKE_SOURCE_DIR}/gen)

if(MSVC)
  target_compile_options(game PRIVATE /O2 /W3 /wd4146 /wd4244 /wd4267 /wd4996 /wd4102 /bigobj)
  target_compile_definitions(game PRIVATE _CRT_SECURE_NO_WARNINGS
    APP_VERSION="${PROJECT_VERSION}" UPDATE_REPO="${UPDATE_REPO}")
  target_link_libraries(game PRIVATE winmm gdi32 user32 winhttp shell32 ole32)
  # Fixed load address: save states hold pointers into the program image,
  # so they stay valid from one run to the next (runtime/snapshot.h).
  target_link_options(game PRIVATE /DYNAMICBASE:NO /FIXED)
  set_target_properties(game PROPERTIES WIN32_EXECUTABLE OFF)
else()
  target_compile_options(game PRIVATE -O2 -Wno-unused-label)
endif()

# Differential instruction tester (recompiled semantics vs interpreter).
# Generate test/insn_tests.c with: python tools/gen_tests.py
if(EXISTS ${CMAKE_SOURCE_DIR}/test/insn_tests.c)
  add_executable(insn_test test/harness.c test/insn_tests.c runtime/interp.c runtime/alu.c runtime/disc.c)
  target_include_directories(insn_test PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${CMAKE_SOURCE_DIR}/gen)
  target_compile_definitions(insn_test PRIVATE RECOMP_TEST _CRT_SECURE_NO_WARNINGS)
  if(MSVC)
    target_compile_options(insn_test PRIVATE /O1 /bigobj /wd4146 /wd4244 /wd4267 /wd4996 /wd4102)
  endif()
endif()

# ALU helper check against an independent reference model (python test/gen_alu_vectors.py)
if(EXISTS ${CMAKE_SOURCE_DIR}/test/alu_vectors.h)
  add_executable(alu_test test/alu_test.c runtime/alu.c)
  target_include_directories(alu_test PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${CMAKE_SOURCE_DIR}/gen ${CMAKE_SOURCE_DIR}/test)
endif()
