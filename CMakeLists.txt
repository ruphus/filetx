cmake_minimum_required(VERSION 3.10)

project(filetx VERSION 0.1.0 LANGUAGES CXX)

include(GenerateExportHeader)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "${PROJECT_NAME} supports only Windows and Linux")
endif()
 
option(FILETX_BUILD_TESTS "Build ${PROJECT_NAME} tests" ON)
option(BUILD_SHARED_LIBS "Build a shared library" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)


file(GLOB_RECURSE FILETX_SOURCE_FILES
    "include/*"
    "src/*.cpp"
    )

add_library(${PROJECT_NAME} ${FILETX_SOURCE_FILES})
add_library(filetx::filetx ALIAS filetx)
target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

generate_export_header(${PROJECT_NAME}
    BASE_NAME "FILETX"
    EXPORT_FILE_NAME "${CMAKE_CURRENT_SOURCE_DIR}/include/filetx/export.h"
)

if(NOT BUILD_SHARED_LIBS)
    target_compile_definitions(${PROJECT_NAME} PUBLIC FILETX_STATIC_DEFINE)
endif()    
    
target_include_directories(${PROJECT_NAME}
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

install(TARGETS ${PROJECT_NAME}
    EXPORT filetxTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/filetx DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT filetxTargets
    FILE filetxTargets.cmake
    NAMESPACE filetx::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/filetx
)

configure_package_config_file(
    cmake/filetxConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/filetxConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/filetx
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/filetxConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/filetxConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/filetxConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/filetx
)

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE /W4 /permissive-)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(FILETX_BUILD_TESTS)
    enable_testing()

    add_executable(filetx_tests tests/transaction_tests.cpp)

    target_link_libraries(filetx_tests PRIVATE filetx::filetx)

    add_test(NAME filetx_tests COMMAND filetx_tests)
endif()
