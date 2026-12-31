# The port's targets, included by the generated build with
# -DWIIKIT_EXTRA=<this file>: the game's own layer linked into wiiboot.
target_sources(wiiboot PRIVATE ${CMAKE_CURRENT_LIST_DIR}/tls.cpp ${CMAKE_CURRENT_LIST_DIR}/spots.cpp ${CMAKE_CURRENT_LIST_DIR}/hunt.cpp ${CMAKE_CURRENT_LIST_DIR}/bottom.cpp ${CMAKE_CURRENT_LIST_DIR}/gyro.cpp)

# mathtest: the game's maths routines called alone, to compare processors (tools/mathtest.cpp)
add_executable(mathtest EXCLUDE_FROM_ALL ${CMAKE_CURRENT_LIST_DIR}/mathtest.cpp)
target_link_libraries(mathtest wiikit_core recomp)
target_link_options(mathtest PRIVATE -Wl,--wrap=_Z17ppc_call_indirectR10PPCContextj)     # calls go to its test_call_indirect, not to core.cpp
