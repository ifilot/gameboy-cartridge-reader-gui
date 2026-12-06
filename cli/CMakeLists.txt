# cartflash: command-line flasher for the writable cartridges (simple and ATF1502).
# Plain C11; builds with GCC or Clang on Linux and with MSVC or MinGW on
# Windows. The version is PROGRAM_VERSION in ../gui/src/config.h, shared
# with the GUI.
cmake_minimum_required(VERSION 3.16)
project(cartflash C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# The protocol and the command line, without a platform.
add_library(cartflash_core STATIC src/cart.c src/commands.c)
target_include_directories(cartflash_core PUBLIC src ${CMAKE_CURRENT_SOURCE_DIR}/../gui/src)

if(WIN32)
    set(PLATFORM_SOURCE src/platform_win32.c)
    set(PLATFORM_LIBS setupapi)
else()
    set(PLATFORM_SOURCE src/platform_posix.c)
    set(PLATFORM_LIBS)
endif()

add_executable(cartflash src/main.c ${PLATFORM_SOURCE})
target_link_libraries(cartflash PRIVATE cartflash_core ${PLATFORM_LIBS})
install(TARGETS cartflash RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    # Every command against an in-memory reader (any platform).
    add_executable(test_cartflash tests/test_cartflash.c tests/fake_reader.c)
    target_link_libraries(test_cartflash PRIVATE cartflash_core)
    add_test(NAME cartflash COMMAND test_cartflash)

    # The POSIX serial code over a pseudo-terminal.
    if(UNIX)
        add_executable(test_serial_pty tests/test_serial_pty.c tests/fake_reader.c
                       ${PLATFORM_SOURCE})
        target_link_libraries(test_serial_pty PRIVATE cartflash_core)
        add_test(NAME serial_pty COMMAND test_serial_pty)
    endif()
endif()
