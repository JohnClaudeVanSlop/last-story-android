# True 60 for Android, for the TEST app only: the changed copy of the game's code (patch60.py, build/recomp60), in build/android-t60.
#   build\android.ps1 -Dir android-t60 -Source recomp60 -Extra tools/true60/t60android.cmake -Configure ...
include(${CMAKE_CURRENT_LIST_DIR}/../android/android.cmake)
target_compile_definitions(main PRIVATE TLS_TRUE60)
target_compile_options(recomp PRIVATE -include ${CMAKE_CURRENT_LIST_DIR}/t60.h)
