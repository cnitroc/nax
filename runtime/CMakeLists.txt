cmake_minimum_required(VERSION 3.22)

project(runtime C)

include(../cmake/cross.cmake)

# release 命令, 在 nax 跟目录下执行
# rm -rf build-runtime &&
# cmake -B build-runtime -S runtime -DCMAKE_TOOLCHAIN_FILE=$(pwd)/cmake/linux-amd64-toolchain.cmake -DCMAKE_VERBOSE_MAKEFILE=ON -DCMAKE_BUILD_TYPE=Release &&
# cmake --build build-runtime --target runtime

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -static")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")

add_compile_definitions(RUNTIME)
add_compile_definitions(LLHTTP_STATIC_LIB)
message("add compile def RUNTIME")

# 启用汇编支持
ENABLE_LANGUAGE(ASM)

set(LIB_OUTPUT_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/../lib")

# release 时的编译优化等级
if (CMAKE_BUILD_TYPE STREQUAL "Release")
    # NDEBUG 会屏蔽 assert
    set(CMAKE_C_FLAGS_RELEASE "-O3 -fno-omit-frame-pointer -DNDEBUG")
endif ()

if (CMAKE_BUILD_TYPE MATCHES Debug)
    message("DEBUGF enabled")
    # runtime debug 标志
    # add_compile_definitions(RUNTIME_DEBUG_LOG)
    add_compile_definitions(TEST_MODE)
    set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -O2 -fno-omit-frame-pointer")
endif ()

include_directories(mbedtls/include)
include_directories(../include)
include_directories(../)

aux_source_directory(../utils UTILS)
FILE(GLOB_RECURSE RUNTIMES ./*c aco/acosw.S)
list(FILTER RUNTIMES EXCLUDE REGEX "^${CMAKE_CURRENT_SOURCE_DIR}/(\\./)?(mimalloc/|malloc\\.c$)")

message("runtime os: ${CMAKE_SYSTEM_NAME} arch: ${CMAKE_SYSTEM_PROCESSOR}")
add_library(runtime STATIC ${RUNTIMES} ${UTILS})

# mimalloc is one object that every program takes whole. -Os of GCC makes calls of its short ways, which takes five times as long
if (CMAKE_SYSTEM_NAME STREQUAL linux)
    add_library(runtime_malloc OBJECT malloc.c)
    target_include_directories(runtime_malloc PRIVATE mimalloc/include mimalloc/src)
    target_compile_options(runtime_malloc PRIVATE -O2 -ffunction-sections -fdata-sections -w)
    if (CMAKE_C_COMPILER_ID STREQUAL GNU)
        # and what nothing reaches from malloc and its like is left out
        set(MALLOC_ENTRIES malloc_start malloc free calloc realloc reallocarray aligned_alloc memalign posix_memalign malloc_usable_size)
        list(TRANSFORM MALLOC_ENTRIES PREPEND "-Wl,-u,")
        set(MALLOC_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/malloc.o)
        add_custom_command(OUTPUT ${MALLOC_OBJECT}
                COMMAND ${CMAKE_C_COMPILER} -r -nostdlib -Wl,--gc-sections ${MALLOC_ENTRIES} $<TARGET_OBJECTS:runtime_malloc> -o ${MALLOC_OBJECT}
                DEPENDS runtime_malloc $<TARGET_OBJECTS:runtime_malloc> VERBATIM)
        target_sources(runtime PRIVATE ${MALLOC_OBJECT})
        set_source_files_properties(${MALLOC_OBJECT} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    else ()
        target_sources(runtime PRIVATE $<TARGET_OBJECTS:runtime_malloc>)
    endif ()
endif ()

# memcmp/memcpy/memmove themselves: the compiler must not make their copy loops calls of memcpy
set_source_files_properties(mem_amd64.c PROPERTIES COMPILE_OPTIONS
        "-fno-builtin;$<$<C_COMPILER_ID:GNU>:-fno-tree-loop-distribute-patterns>")

set_target_properties(runtime PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY ${LIB_OUTPUT_PREFIX}/${CMAKE_SYSTEM_NAME}_${CMAKE_SYSTEM_PROCESSOR})

# 链接 libuv
target_link_libraries(runtime uv)

message("runtime register success")
