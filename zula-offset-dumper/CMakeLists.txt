cmake_minimum_required(VERSION 3.15)

project(ZulaOffsetDumper LANGUAGES CXX)

add_executable(ZulaOffsetDumper main.cpp)
target_compile_features(ZulaOffsetDumper PRIVATE cxx_std_17)
target_compile_definitions(ZulaOffsetDumper PRIVATE UNICODE _UNICODE)

if(MSVC)
    target_compile_options(ZulaOffsetDumper PRIVATE
        /W4
        /permissive-
        /EHsc
        /utf-8
        /Zc:__cplusplus
    )
endif()

set_property(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT ZulaOffsetDumper)
