cmake_minimum_required(VERSION 3.22)
project(breakcore6d CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(breakcore6d SHARED breakcore_jni.cpp seq_jni.cpp)
target_include_directories(breakcore6d PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(breakcore6d PRIVATE -Wall -Wextra)
target_link_libraries(breakcore6d android log aaudio)
