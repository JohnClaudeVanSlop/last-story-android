# The Android targets, included by the generated build with -DWIIKIT_EXTRA=<this file>
# and the NDK's toolchain file: the game as libmain.so, which SDL's activity loads.
#   KHRONOS_INCLUDE   a folder with GL/glcorearb.h (the NDK has only the ES headers)
set(_tools ${CMAKE_CURRENT_LIST_DIR}/..)
target_include_directories(wiikit_hw PRIVATE ${KHRONOS_INCLUDE})
# armv8.2: processors from about 2018 on (Snapdragon 845, 865, 870), no device is turned away; tuned for the two we have
# (Cortex-A720 and A520; X3, A715, A710, A510), with their single-instruction locks. kit.py has the same for the part made on the device.
foreach(_t wiikit_hw wiikit_core)
    target_compile_options(${_t} PRIVATE -march=armv8.2-a+aes -mtune=cortex-a710 -O3)
endforeach()
# Names stay inside the library: else each of the game's calls goes through a table that another library could change.
# What Java and SDL look up is marked for it (JNIEXPORT, SDL_main).
foreach(_t wiikit_hw wiikit_core recomp)
    target_compile_options(${_t} PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
endforeach()
target_compile_options(recomp PRIVATE -march=armv8.2-a -mtune=cortex-a710)
set_target_properties(wiiboot PROPERTIES EXCLUDE_FROM_ALL ON)
add_library(main SHARED ${WIIKIT_RUNTIME}/wiiboot.cpp ${_tools}/tls.cpp ${_tools}/spots.cpp ${_tools}/bottom.cpp ${_tools}/gyro.cpp ${CMAKE_CURRENT_LIST_DIR}/app.cpp)
option(SPLIT "the game as a library of its own, libgame.so (runtime/part.h): libmain.so then holds nothing of it" OFF)
if(SPLIT)
    foreach(_t wiikit_hw wiikit_core main recomp)
        target_compile_definitions(${_t} PRIVATE WIIKIT_SPLIT=1)
    endforeach()
    target_link_libraries(main wiikit_core wiikit_hw log android)
    target_link_options(main PRIVATE -Wl,-Bsymbolic -Wl,-soname,libmain.so)
    add_library(game SHARED EXCLUDE_FROM_ALL ${WIIKIT_RUNTIME}/part.cpp)
    target_compile_definitions(game PRIVATE WIIKIT_SPLIT=1)
    target_compile_options(game PRIVATE -fvisibility=hidden)
    target_link_libraries(game recomp main)
    target_link_options(game PRIVATE -nostdlib++ -Wl,-Bsymbolic -Wl,--gc-sections -Wl,-z,max-page-size=16384)
else()
    target_link_libraries(main wiikit_core wiikit_hw recomp log android)
endif()
target_compile_options(main PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
# the runtime's files optimised as one (the game's stores reach the command parser through three of them)
foreach(_t wiikit_hw wiikit_core main)
    target_compile_options(${_t} PRIVATE -flto=thin)
endforeach()
target_link_options(main PRIVATE -flto=thin -Wl,--thinlto-jobs=2)
# the C++ library inside, nothing but SDL's entry points out
target_link_options(main PRIVATE -Wl,--gc-sections -Wl,-z,max-page-size=16384)

# mathtest: the game's maths routines called alone, to compare processors (tools/mathtest.cpp)
add_executable(mathtest EXCLUDE_FROM_ALL ${CMAKE_CURRENT_LIST_DIR}/../mathtest.cpp)
target_link_libraries(mathtest wiikit_core recomp)          # (with -static it ran in an emulator on the PC too, but hot and cold code of a profiled build lie too far apart for the fixed libc)
target_link_options(mathtest PRIVATE -Wl,--wrap=_Z17ppc_call_indirectR10PPCContextj)     # calls go to its test_call_indirect, not to core.cpp
