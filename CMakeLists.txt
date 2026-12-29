cmake_minimum_required(VERSION 3.16)

# Project definition
project(VSocker VERSION 1.2.0 LANGUAGES C)

# Set C standard
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Why is this not default?
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Compiler warnings
add_compile_options(
    -Wall
    -Wextra
    -Wpedantic
)

# Include directories
include_directories(include)

# Host executable
add_executable(vsocker_host src/host.c src/lib.c)

# Guest executable
add_executable(vsocker_guest src/guest.c src/lib.c)

# Install
install(TARGETS
    vsocker_host
    vsocker_guest
    RUNTIME DESTINATION bin
)
