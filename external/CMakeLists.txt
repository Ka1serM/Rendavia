#! A browser runs only the app, and the app needs none of these libraries.
if(PLATFORM_WEB)
    return()
endif()

foreach(submodule libzip zlib reproc glaze doctest zstd)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${submodule}/.git")
        message(FATAL_ERROR "external/${submodule} is missing. Run: git submodule update --init --recursive")
    endif()
endforeach()

function(add_external_subdirectory source)
    add_compile_options(-w)
    add_subdirectory(${source} ${ARGN} EXCLUDE_FROM_ALL SYSTEM)
endfunction()

add_library(sqlite STATIC sqlite/sqlite3.c)
target_include_directories(sqlite SYSTEM PUBLIC sqlite)
target_compile_definitions(sqlite PRIVATE SQLITE_DQS=0 SQLITE_OMIT_LOAD_EXTENSION SQLITE_OMIT_DEPRECATED SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1 SQLITE_THREADSAFE=2)
target_compile_options(sqlite PRIVATE -w)

set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)
add_external_subdirectory(zlib)
add_library(ZLIB::ZLIB ALIAS zlibstatic)
#! libzip calls find_package(ZLIB), and CMake reads a config file in this folder before it searches the system.
file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/zlib-config.cmake" "\
set(ZLIB_FOUND TRUE)
set(ZLIB_VERSION 1.4)
set(ZLIB_VERSION_STRING 1.4)
set(ZLIB_LIBRARIES ZLIB::ZLIB)
set(ZLIB_LINK_LIBRARY_NAME z)
")
file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/zlib-config-version.cmake" "\
set(PACKAGE_VERSION 1.4)
set(PACKAGE_VERSION_COMPATIBLE TRUE)
")

foreach(libzip_option ENABLE_COMMONCRYPTO ENABLE_GNUTLS ENABLE_OPENSSL ENABLE_WINDOWS_CRYPTO ENABLE_BZIP2 ENABLE_LZMA ENABLE_ZSTD
        BUILD_TOOLS BUILD_REGRESS BUILD_OSSFUZZ BUILD_EXAMPLES BUILD_DOC LIBZIP_DO_INSTALL)
    set(${libzip_option} OFF CACHE BOOL "" FORCE)
endforeach()
add_external_subdirectory(libzip)

set(REPROC++ ON CACHE BOOL "" FORCE)
set(REPROC_INSTALL OFF CACHE BOOL "" FORCE)
add_external_subdirectory(reproc)

set(glaze_INSTALL OFF CACHE BOOL "" FORCE)
add_external_subdirectory(glaze)

#! The hub only reads zstd blend files, so it builds only the decompressor of zstd.
file(GLOB zstd_sources zstd/lib/common/*.c zstd/lib/decompress/*.c)
add_library(zstd STATIC ${zstd_sources})
target_include_directories(zstd SYSTEM PUBLIC zstd/lib)
target_compile_definitions(zstd PRIVATE ZSTD_DISABLE_ASM ZSTD_LEGACY_SUPPORT=0 ZSTD_MULTITHREAD=0)
target_compile_options(zstd PRIVATE -w)

set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
set(DOCTEST_WITH_MAIN_IN_STATIC_LIB OFF CACHE BOOL "" FORCE)
add_external_subdirectory(doctest)
