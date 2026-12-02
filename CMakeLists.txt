cmake_minimum_required(VERSION 3.21)
project(Call_Of_Duty_World_At_War_Recomp LANGUAGES CXX)

# Call of Duty: World at War (NTSC-U, SLUS-21746) on BozoEngine: the game's EE code recompiled by bozo-recomp, every
# library and kernel call answered natively by the engine's runtime. No PS2 hardware model, no interpreter.
# The ELF comes from the player's own disc (scripts/extract_iso.sh puts it in game/).
#
# Laid out as Amplitude_Recomp's (a stripped executable: recomp/cod5_symbols.txt names its libraries) and
# Breath_Of_Fire_Dragon_Quarter_Recomp's runtime.

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(COD5_GAME_DIR "${CMAKE_SOURCE_DIR}/game" CACHE PATH "User-owned extracted disc files")
set(COD5_ISO "${CMAKE_SOURCE_DIR}/SLUS-21746 (1.00).iso" CACHE FILEPATH "User-owned NTSC-U disc image")
if(NOT EXISTS "${COD5_ISO}")
  message(WARNING "${COD5_ISO}: no disc image there; the runners will need --iso FILE (or set -DCOD5_ISO=FILE)")
endif()
# BozoEngine: the release cmake/bozo_engine.json pins, fetched into BozoEngine/ (cmake/bozo_engine_fetch.cmake), unless
# BOZO_ENGINE_DIR names another tree (development: a BozoEngine checkout).
set(BOZO_ENGINE_DIR "" CACHE PATH "BozoEngine's source tree (default: the release cmake/bozo_engine.json pins, in BozoEngine/)")
if(NOT BOZO_ENGINE_DIR OR BOZO_ENGINE_DIR STREQUAL "${CMAKE_SOURCE_DIR}/BozoEngine")
  include("${CMAKE_SOURCE_DIR}/cmake/bozo_engine_fetch.cmake")
  set(BOZO_ENGINE_DIR "${bozo_engine_tree}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/cmake/bozo_engine.json")
endif()
option(COD5_WINDOW "Build the SDL3 native game window (codwaw) next to cod5-headless" ON)
set(BOZO_APP ${COD5_WINDOW} CACHE BOOL "" FORCE)
set(BOZO_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(BOZO_REQUIRE_FFMPEG OFF CACHE BOOL "The movies need native decoding (not wired up yet)")
add_subdirectory("${BOZO_ENGINE_DIR}" BozoEngine)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(cod5_elf ${COD5_GAME_DIR}/SLUS_217.46)
set(cod5_symbols ${CMAKE_SOURCE_DIR}/recomp/cod5_symbols.txt)
# cod5_prep: the lists made before translation; cod5_gen: bozo-recomp's output only (it removes any other cod5_* file).
set(cod5_prep ${CMAKE_BINARY_DIR}/cod5_prep)
set(cod5_gen ${CMAKE_BINARY_DIR}/cod5_gen)
file(MAKE_DIRECTORY ${cod5_prep} ${cod5_gen})
if(NOT EXISTS ${cod5_elf})
  message(FATAL_ERROR "${cod5_elf} not found: run scripts/extract_iso.sh <iso> first")
endif()
file(GLOB cod5_port_sources CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/cod5_*.cpp)

# The image bozo-recomp translates and the runner loads (tools/cod5_prepare.py: the SHA-1 checked).
set(cod5_image ${cod5_prep}/cod5.elf)
add_custom_command(OUTPUT ${cod5_image}
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_prepare.py ${cod5_elf} ${cod5_image}
  DEPENDS ${cod5_elf} ${CMAKE_SOURCE_DIR}/tools/cod5_prepare.py
  COMMENT "Preparing SLUS_217.46")

# The externals: library and kernel functions named by the symbol map become stubs the runtime answers; every address
# the port registers (tools/cod5_overrides_list.py scans runtime/) becomes an override or a native site. The names the
# game's own code keeps (recomp/cod5_guest_names.txt) are left out of the map it reads.
set(cod5_externals ${cod5_prep}/cod5_externals.txt)
set(cod5_guest_names ${CMAKE_SOURCE_DIR}/recomp/cod5_guest_names.txt)
set(cod5_symbols_native ${cod5_prep}/cod5_symbols_native.txt)
add_custom_command(OUTPUT ${cod5_externals}
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_overrides_list.py ${CMAKE_SOURCE_DIR}/runtime ${cod5_prep}/cod5_overrides.txt
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_symbols_native.py ${cod5_symbols} ${cod5_guest_names} ${cod5_symbols_native}
  COMMAND bozo-externals ${cod5_image} ${cod5_externals} --symbols ${cod5_symbols_native} --overrides ${cod5_prep}/cod5_overrides.txt
  DEPENDS bozo-externals ${cod5_image} ${cod5_symbols} ${cod5_guest_names} ${CMAKE_SOURCE_DIR}/tools/cod5_symbols_native.py
          ${CMAKE_SOURCE_DIR}/tools/cod5_overrides_list.py ${cod5_port_sources}
  COMMENT "Listing the externals of SLUS_217.46")

set(cod5_chunks 48)
set(cod5_sources ${cod5_gen}/cod5_functions.h ${cod5_gen}/cod5_table.cpp)
math(EXPR cod5_last "${cod5_chunks} - 1")
foreach(i RANGE ${cod5_last})
  if(i LESS 10)
    list(APPEND cod5_sources ${cod5_gen}/cod5_00${i}.cpp)
  else()
    list(APPEND cod5_sources ${cod5_gen}/cod5_0${i}.cpp)
  endif()
endforeach()
add_custom_command(OUTPUT ${cod5_sources}
  COMMAND bozo-recomp ${cod5_image} ${cod5_gen} --prefix cod5 --files ${cod5_chunks} --no-comments
          --externals ${cod5_externals} --symbols ${cod5_symbols} --report ${cod5_prep}/cod5_report.txt
  DEPENDS bozo-recomp ${cod5_image} ${cod5_externals} ${cod5_symbols}
  COMMENT "Recompiling SLUS_217.46")
# The VU1 microprograms of .vutext as C++ (tools/cod5_vu1_gen.py; runtime/cod5_vu1.cpp runs them). Entries beyond
# micro address 0 and the pairs after each E bit: recomp/cod5_vu1_entries.txt (MSCAL targets the runs reported).
set(cod5_vu1_cpp ${cod5_prep}/cod5_vu1_programs.cpp)
set(cod5_vu1_entries ${CMAKE_SOURCE_DIR}/recomp/cod5_vu1_entries.txt)
add_custom_command(OUTPUT ${cod5_vu1_cpp}
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_vu1_gen.py ${cod5_elf} ${cod5_vu1_cpp} ${cod5_vu1_entries}
  DEPENDS ${cod5_elf} ${cod5_vu1_entries} ${CMAKE_SOURCE_DIR}/tools/cod5_vu1_gen.py ${CMAKE_SOURCE_DIR}/tools/cod5_vu0_pairs.py
  COMMENT "Translating the VU1 microprograms")
list(APPEND cod5_sources ${cod5_vu1_cpp})
set_source_files_properties(${cod5_vu1_cpp} PROPERTIES COMPILE_OPTIONS "-O2")
# The VU0 microprogram (the image Asura's VU0 init sends, 4 entries) as C++ (tools/cod5_vu0_gen.py): Registry::vu0Program.
set(cod5_vu0_cpp ${cod5_prep}/cod5_vu0_programs.cpp)
add_custom_command(OUTPUT ${cod5_vu0_cpp}
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_vu0_gen.py ${cod5_elf} ${cod5_vu0_cpp}
  DEPENDS ${cod5_elf} ${CMAKE_SOURCE_DIR}/tools/cod5_vu0_gen.py ${CMAKE_SOURCE_DIR}/tools/cod5_vu0_pairs.py
  COMMENT "Translating the VU0 microprogram")
list(APPEND cod5_sources ${cod5_vu0_cpp})
add_custom_target(cod5_generate DEPENDS ${cod5_sources})

add_library(cod5_game STATIC ${cod5_sources})
target_link_libraries(cod5_game PUBLIC bozo_runtime_headers)
target_include_directories(cod5_game PUBLIC ${cod5_gen} PRIVATE ${CMAKE_SOURCE_DIR}/runtime)
target_compile_options(cod5_game PRIVATE -O1 -w -ffp-contract=off)

# The IOP sound modules, statically compiled from the player's disc (tools/cod5_bozo_audio.py, docs/native-irx.md in
# BozoEngine): Sony's LIBSD and SDRDRV, Rebellion's STREAM.
set(cod5_audio_gen ${CMAKE_BINARY_DIR}/cod5_audio_gen)
set(cod5_audio_names LIBSD SDRDRV STREAM)
set(cod5_audio_outputs ${cod5_audio_gen}/cod5_audio_modules.h)
set(cod5_audio_inputs)
set(cod5_audio_code)
foreach(module ${cod5_audio_names})
  string(TOLOWER "${module}" lower)
  list(APPEND cod5_audio_outputs ${cod5_audio_gen}/${lower}_iop.cpp)
  list(APPEND cod5_audio_code ${cod5_audio_gen}/${lower}_iop.cpp)
  list(APPEND cod5_audio_inputs ${COD5_GAME_DIR}/IRX/${module}.IRX)
endforeach()
add_custom_command(OUTPUT ${cod5_audio_outputs}
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/tools/cod5_bozo_audio.py ${COD5_GAME_DIR} ${cod5_audio_gen} ${BOZO_ENGINE_DIR}
  DEPENDS ${cod5_audio_inputs} ${CMAKE_SOURCE_DIR}/tools/cod5_bozo_audio.py
          ${BOZO_ENGINE_DIR}/tools/native_irx/relocate.py ${BOZO_ENGINE_DIR}/tools/native_irx/recompile.py
  COMMENT "Statically recompiling the IOP sound modules")
add_custom_target(cod5_native_audio DEPENDS ${cod5_audio_outputs})
add_library(cod5_audio_code OBJECT ${cod5_audio_code})
target_link_libraries(cod5_audio_code PRIVATE bozo_runtime_headers)
target_compile_options(cod5_audio_code PRIVATE -O1 -w)

set(cod5_runtime_sources ${cod5_port_sources} $<TARGET_OBJECTS:cod5_audio_code>)
list(FILTER cod5_runtime_sources EXCLUDE REGEX "cod5_main\\.cpp$")
set(cod5_defs COD5_DEFAULT_ELF="${cod5_image}" COD5_DEFAULT_ISO="${COD5_ISO}" COD5_SYMBOL_MAP="${cod5_symbols}")

add_executable(cod5-headless runtime/cod5_main.cpp ${cod5_runtime_sources})
target_link_libraries(cod5-headless PRIVATE cod5_game bozo_host)
target_include_directories(cod5-headless PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${cod5_audio_gen})
add_dependencies(cod5-headless cod5_native_audio)
target_compile_definitions(cod5-headless PRIVATE ${cod5_defs})
if(MINGW)
  target_link_options(cod5-headless PRIVATE -static)
endif()

# The game in a window (SDL3, OpenGL 3.3): the same port, the PC's pads and sound.
if(COD5_WINDOW)
  add_executable(codwaw runtime/cod5_main.cpp ${cod5_runtime_sources})
  target_link_libraries(codwaw PRIVATE cod5_game bozo_host bozo_app)
  target_include_directories(codwaw PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${cod5_audio_gen})
  add_dependencies(codwaw cod5_native_audio)
  target_compile_definitions(codwaw PRIVATE COD5_WITH_WINDOW ${cod5_defs})
  if(WIN32)
    # The window's icon (docs/branding/make_logo.py), the UTF-8 manifest and the version information.
    enable_language(RC)
    set_source_files_properties(runtime/app/codwaw.rc PROPERTIES OBJECT_DEPENDS
      "${CMAKE_SOURCE_DIR}/runtime/app/codwaw.ico;${CMAKE_SOURCE_DIR}/runtime/app/codwaw.manifest")
    target_sources(codwaw PRIVATE runtime/app/codwaw.rc)
  endif()
  if(MINGW)
    target_link_options(codwaw PRIVATE -static)
    get_filename_component(cod5_toolchain_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    add_custom_command(TARGET codwaw POST_BUILD
      COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:codwaw> -DSEARCH=${cod5_toolchain_bin}
              -P ${CMAKE_SOURCE_DIR}/cmake/copy_runtime_dlls.cmake)
  endif()
endif()
