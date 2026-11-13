cmake_minimum_required(VERSION 3.20)
project(DayForce LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "DayForce must be built 32-bit (Win32) to match Wow.exe. Use -A Win32.")
endif()

add_library(DayForce SHARED
    dllmain.cpp
    DayForce.def
)

set_target_properties(DayForce PROPERTIES
    OUTPUT_NAME "version"
    SUFFIX ".dll"
)

target_compile_definitions(DayForce PRIVATE UNICODE _UNICODE)
