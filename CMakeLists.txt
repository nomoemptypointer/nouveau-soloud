cmake_minimum_required (VERSION 3.10)

project (SoLoud)

# The examples are built by default when CMake is pointed at the repository
# root, so an IDE such as CLion can open this folder, configure, and build or
# run any demo target (for example SoLoud_midi_render or SoLoud_welcome).
set (SOLOUD_BUILD_DEMOS ON CACHE BOOL "Set to ON for building demos")

# The examples need an audio backend to play sound. On Windows, enable the two
# built-in system backends by default so the demos make sound out of the box.
if (WIN32)
	set (SOLOUD_BACKEND_WASAPI ON CACHE BOOL "Set to ON for building WASAPI backend")
	set (SOLOUD_BACKEND_WINMM ON CACHE BOOL "Set to ON for building WINMM backend")
endif ()

add_subdirectory (contrib)
