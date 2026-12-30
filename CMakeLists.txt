# Builds tensorpack, the model compressor, on Windows (Visual Studio or MinGW) and,
# if you prefer CMake to compile.sh, on Linux. compile.ps1 drives this on Windows.
#
#   cmake -S . -B build/.work
#   cmake --build build/.work --config Release
#
# The program lands in build/.work/out. Every .cpp in src/formats and src/codecs is
# built in, as with compile.sh.
cmake_minimum_required(VERSION 3.16)
project(SmartPack CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# A download for other people's computers must run on any x86-64 CPU, so tuning for
# this one (-march=native) is off unless asked for.
option(SMARTPACK_NATIVE "Tune for this computer's CPU; the result may not run on others" OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out")
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set("CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config}" "${CMAKE_BINARY_DIR}/out")
endforeach()

file(GLOB MODULES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/formats/*.cpp" "${CMAKE_SOURCE_DIR}/src/codecs/*.cpp")
add_executable(tensorpack "${CMAKE_SOURCE_DIR}/src/tensorpack.cpp" ${MODULES})
target_include_directories(tensorpack PRIVATE "${CMAKE_SOURCE_DIR}/src")

find_package(Threads REQUIRED)
target_link_libraries(tensorpack PRIVATE Threads::Threads)

if(MSVC)
    target_compile_options(tensorpack PRIVATE /O2 /EHsc /utf-8)
    target_compile_definitions(tensorpack PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(tensorpack PRIVATE -O3)
    if(SMARTPACK_NATIVE)
        target_compile_options(tensorpack PRIVATE -march=native)
    endif()
endif()

if(WIN32)
    target_link_libraries(tensorpack PRIVATE shell32)
    if(MINGW)
        # one self-contained .exe: no MinGW runtime DLLs to ship beside it
        target_link_options(tensorpack PRIVATE -static)
    endif()
endif()
