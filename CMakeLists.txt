cmake_minimum_required(VERSION 3.22)
project(beresta VERSION 0.1 LANGUAGES C)

# setting C standard
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

# enable compile commands for tools like clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# set default build type if not specified
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(BRS_TESTS "Build the tests" ON)
option(BRS_TRANSPORT "Build the libcurl transports (S3, WebDAV) and the CLI" ON)
option(BRS_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(BRS_WERROR "Treat warnings as errors" OFF)
option(BRS_GTK "Build the GTK app (apps/linux) when GTK 4 and libadwaita are found" ON)

# define _GNU_SOURCE on Linux to enable GNU extensions
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_GNU_SOURCE)
endif()

if(BRS_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()

# system libraries: libsodium and zstd everywhere, libcurl for the desktop transports only
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium>=1.0.18)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd>=1.4)
if(BRS_TRANSPORT)
  pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.87)
endif()

# vendored sources, built before our warnings are set
add_subdirectory(third_party)

# our own code: warnings on
set(BRS_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wno-unused-parameter)
if(BRS_WERROR)
  list(APPEND BRS_WARNINGS -Werror)
endif()

# brs_module(<name> SOURCES ... DEPS ...): a static library brs_<name> of src/<name>, with
# include/ and src/ on its include path, so a module includes another as "util/buf.h"
function(brs_module name)
  cmake_parse_arguments(M "" "" "SOURCES;DEPS" ${ARGN})
  add_library(brs_${name} STATIC ${M_SOURCES})
  target_include_directories(brs_${name} PUBLIC ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
  target_compile_options(brs_${name} PRIVATE ${BRS_WARNINGS})
  target_link_libraries(brs_${name} PUBLIC ${M_DEPS})
endfunction()

add_subdirectory(src/util)
add_subdirectory(src/crypto)
add_subdirectory(src/crdt)
add_subdirectory(src/md)
add_subdirectory(src/search)
add_subdirectory(src/blob)
add_subdirectory(src/store)
add_subdirectory(src/sync)
add_subdirectory(src/transport)
add_subdirectory(src/api)
if(BRS_TRANSPORT)
  add_subdirectory(tools/cli)
endif()

if(BRS_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# the Linux app: GTK 4 + libadwaita, skipped (with a note) where they are missing
if(BRS_GTK AND BRS_TRANSPORT)
  add_subdirectory(apps/linux)
endif()
