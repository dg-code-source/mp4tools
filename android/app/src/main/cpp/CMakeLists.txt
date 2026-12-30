cmake_minimum_required(VERSION 3.22.1)
project(mp4split_jni C)

add_library(mp4split_jni SHARED
    mp4split_jni.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/mp4split.c
)

target_include_directories(mp4split_jni PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src
)

target_compile_options(mp4split_jni PRIVATE
    -O2 -Wall -Wextra -Werror
)

target_compile_definitions(mp4split_jni PRIVATE
    _FILE_OFFSET_BITS=64
)

find_library(log-lib log)
target_link_libraries(mp4split_jni ${log-lib})
