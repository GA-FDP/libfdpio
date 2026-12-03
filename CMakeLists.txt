cmake_minimum_required(VERSION 3.16)
project(fdpio VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_definitions(_LARGEFILE_SOURCE _LARGEFILE64_SOURCE _FILE_OFFSET_BITS=64)

find_package(CURL REQUIRED)
find_package(tinyxml2 REQUIRED)
find_package(Threads REQUIRED)

# Internals as an object library so the tests can reach them; the shared
# library exports only the fdpio_* C API.
add_library(fdpio_core OBJECT src/fdpio.cpp src/http.cpp src/pelican.cpp src/davxml.cpp)
target_include_directories(fdpio_core PUBLIC include src)
target_link_libraries(fdpio_core PUBLIC CURL::libcurl tinyxml2::tinyxml2 Threads::Threads)

add_library(fdpio SHARED $<TARGET_OBJECTS:fdpio_core>)
target_include_directories(fdpio PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(fdpio PRIVATE CURL::libcurl tinyxml2::tinyxml2 Threads::Threads)
if(APPLE)
    target_link_options(fdpio PRIVATE "LINKER:-exported_symbol,_fdpio_*")
else()
    target_link_options(fdpio PRIVATE
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/fdpio.map"
        "LINKER:-Bdynamic")
endif()
# SOVERSION follows the package major: libfdpio.so.3 (legacy libfdpio 1.x shipped .so.1).
set_target_properties(fdpio PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR}
                      PUBLIC_HEADER include/fdpio.h)

include(GNUInstallDirs)
install(TARGETS fdpio
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/fdpio)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/fdpio.pc.in ${CMAKE_CURRENT_BINARY_DIR}/fdpio.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/fdpio.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)

option(BUILD_TESTS "Build tests" ON)
if(BUILD_TESTS)
    enable_testing()
    find_path(DOCTEST_INCLUDE_DIR NAMES doctest/doctest.h REQUIRED)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(FAKE ${CMAKE_CURRENT_SOURCE_DIR}/tests/with_fake_pelican.sh)

    function(fdpio_test name)
        add_executable(${name} tests/${name}.cpp)
        target_include_directories(${name} PRIVATE ${DOCTEST_INCLUDE_DIR})
        target_link_libraries(${name} PRIVATE fdpio_core)
        install(TARGETS ${name} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endfunction()

    fdpio_test(test_units)
    add_test(NAME units COMMAND test_units)

    fdpio_test(test_fdpio)
    add_test(NAME fdpio COMMAND test_fdpio)

    fdpio_test(test_fdpio_lazy_init)
    add_test(NAME lazy_init COMMAND test_fdpio_lazy_init)

    fdpio_test(test_fdpio_fake)
    add_test(NAME fake COMMAND ${FAKE} ${Python3_EXECUTABLE} $<TARGET_FILE:test_fdpio_fake>)

    fdpio_test(test_fdpio_fork)
    add_test(NAME fork COMMAND ${FAKE} ${Python3_EXECUTABLE} $<TARGET_FILE:test_fdpio_fork>)

    install(PROGRAMS tests/with_fake_pelican.sh tests/fake_pelican.py
            DESTINATION ${CMAKE_INSTALL_DATADIR}/fdpio/tests)
endif()
