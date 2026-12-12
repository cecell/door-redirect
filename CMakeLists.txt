cmake_minimum_required(VERSION 3.21)

# Version = major.minor from version.txt + a build number that tools\build-plugin.ps1 increments
# whenever the source changed since the last successful build.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt" PLUGIN_BASE_VERSION LIMIT_COUNT 1)
if(NOT DEFINED PLUGIN_BUILD_NUMBER)
	set(PLUGIN_BUILD_NUMBER 0)
endif()

project(
	DoorRedirect
	LANGUAGES CXX
	VERSION ${PLUGIN_BASE_VERSION}.${PLUGIN_BUILD_NUMBER}
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(COMMONLIB_DIR "C:/repos/CommonLibSSE-NG" CACHE PATH "CommonLibSSE-NG source checkout")
if(NOT EXISTS "${COMMONLIB_DIR}/CMakeLists.txt")
	include(FetchContent)
	# SOURCE_SUBDIR names nothing, so this only downloads; add_subdirectory below does the rest.
	FetchContent_Declare(commonlib
		GIT_REPOSITORY https://github.com/alandtse/CommonLibSSE-NG.git
		GIT_TAG 5decf47b01dde5501b03afaa91cd4d182e793cca
		SOURCE_SUBDIR no-cmake-here)
	FetchContent_MakeAvailable(commonlib)
	set(COMMONLIB_DIR "${commonlib_SOURCE_DIR}")
endif()

# SE + AE in one DLL; VR is a separate game we don't target. The hooks themselves are AE-only and run only on 1.6.1170 and
# 1.7.104 (src/GameSupport.h; main.cpp installs nothing elsewhere). add_commonlibsse_plugin below declares Address Library
# version independence and struct independence (no STRUCT_DEPENDENT, no COMPATIBLE_RUNTIMES), so SKSE loads the DLL on
# 1.6.1170 and 1.7.104 alike and the version gate in main.cpp decides what runs.
set(ENABLE_SKYRIM_SE ON CACHE BOOL " " FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL " " FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL " " FORCE)
set(BUILD_TESTS OFF CACHE BOOL " " FORCE)

add_subdirectory(${COMMONLIB_DIR} CommonLibSSE EXCLUDE_FROM_ALL)
include(${COMMONLIB_DIR}/cmake/CommonLibSSE.cmake)

# Game-independent parts, shared by the plugin and the unit tests.
set(CORE_SOURCES
	src/Crc32.cpp
	src/Condition.cpp
	src/Rules.cpp
	src/PatchFile.cpp
	src/Checks.cpp
)

add_commonlibsse_plugin(${PROJECT_NAME}
	AUTHOR "Cecell"
	SOURCES
		src/main.cpp
		src/Game.cpp
		src/Hooks.cpp
		src/Placement.cpp
		src/Session.cpp
		src/Console.cpp
		src/ConsoleHook.cpp
		${CORE_SOURCES}
)
find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE nlohmann_json::nlohmann_json shell32)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE
	PLUGIN_VERSION_STRING="${PROJECT_VERSION}")
target_precompile_headers(${PROJECT_NAME} PRIVATE include/PCH.h)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Unit tests for the rule files, conditions and CRC (no game needed).
enable_testing()
add_executable(door_tests tests/tests.cpp ${CORE_SOURCES})
target_link_libraries(door_tests PRIVATE nlohmann_json::nlohmann_json)
target_compile_features(door_tests PRIVATE cxx_std_23)
target_precompile_headers(door_tests PRIVATE tests/PCH.h)
target_include_directories(door_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(door_tests PRIVATE DOOR_CONFIG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/config/DoorRedirect")
add_test(NAME door_tests COMMAND door_tests)
