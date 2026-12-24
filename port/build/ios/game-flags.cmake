# Used by build.py to have CMakeLists.txt list the units and their flags (compile_commands.json); nothing is built with
# it. The aarch64 Linux configuration is the closest: LP64 host code and the game's 64-bit MS-ABI code.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(HALO3_PORT_TARGET linux)
set(HALO3_PORT_ARCH aarch64)
set(CMAKE_C_COMPILER_WORKS 1)
set(CMAKE_CXX_COMPILER_WORKS 1)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
# The unit that needs FreeType is not part of the iOS build.
set(HALO3_FREETYPE_INCLUDE_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE PATH "")
