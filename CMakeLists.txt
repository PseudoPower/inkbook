cmake_minimum_required(VERSION 3.16)

# ---------------------------------------------------------------------------
# ESP-IDF component mode: compile ONLY libs/ikb/src/*.c (pure C11, zero OS
# or third_party dependencies). Excludes port/, tools/, tests/, third_party/.
# ---------------------------------------------------------------------------
if(ESP_PLATFORM)
    file(GLOB IKB_COMPONENT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/src/*.c")
    idf_component_register(
        SRCS ${IKB_COMPONENT_SRCS}
        INCLUDE_DIRS "libs/ikb/include"
    )
    set_property(TARGET ${COMPONENT_LIB} PROPERTY C_STANDARD 11)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow)
    return()
endif()

# ---------------------------------------------------------------------------
# Desktop / POSIX standalone or subproject mode
# ---------------------------------------------------------------------------
project(inkbook VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(IKB_IS_TOP_LEVEL ON)
else()
    set(IKB_IS_TOP_LEVEL OFF)
endif()

option(IKB_BUILD_TOOLS "Build InkBook CLI tools" ${IKB_IS_TOP_LEVEL})
option(IKB_BUILD_TESTS "Build InkBook unit and mutation tests" ${IKB_IS_TOP_LEVEL})
option(IKB_SANITIZE    "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(IKB_FUZZ        "Build native libFuzzer targets (-fsanitize=fuzzer,address,undefined)" OFF)

set(IKB_STRICT_WARN_FLAGS
    -Wall
    -Wextra
    -Werror
    -Wpedantic
    -Wshadow
)

if(IKB_IS_TOP_LEVEL AND IKB_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
endif()

# Core format & codec library: pure C11, ZERO external or OS dependencies
add_library(ikb STATIC
    libs/ikb/src/ikb_crc32.c
    libs/ikb/src/ikb_packbits.c
    libs/ikb/src/ikb_lz4.c
    libs/ikb/src/ikb_pixel.c
    libs/ikb/src/ikb_chapter.c
    libs/ikb/src/ikb_book.c
)
add_library(inkbook::ikb ALIAS ikb)
target_include_directories(ikb
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/src"
)
target_compile_options(ikb PRIVATE ${IKB_STRICT_WARN_FLAGS} -Wconversion)
if(NOT IKB_SANITIZE AND NOT IKB_FUZZ AND NOT CMAKE_C_FLAGS MATCHES "fsanitize")
    target_compile_options(ikb PRIVATE -Wframe-larger-than=512)
endif()

# Optional POSIX / stdio platform adapter (not part of ESP-IDF build)
add_library(ikb_port STATIC
    libs/ikb/port/ikb_stdio.c
)
add_library(inkbook::ikb_port ALIAS ikb_port)
target_include_directories(ikb_port
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/port"
)
target_link_libraries(ikb_port PUBLIC ikb)
target_compile_definitions(ikb_port PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(ikb_port PRIVATE ${IKB_STRICT_WARN_FLAGS})

# Third-party ZIP + image decoder translation unit (used ONLY by epub2ikb & converter tests)
if(IKB_BUILD_TOOLS OR IKB_BUILD_TESTS)
    set(IKB_STB_IMAGE_IMPL_C "${CMAKE_CURRENT_BINARY_DIR}/ikb_stb_image_impl.c")
    if(NOT EXISTS "${IKB_STB_IMAGE_IMPL_C}")
        file(WRITE "${IKB_STB_IMAGE_IMPL_C}"
            "#define STB_IMAGE_IMPLEMENTATION\n"
            "#define STBI_NO_LINEAR\n"
            "#define STBI_NO_HDR\n"
            "#define STBI_MAX_DIMENSIONS 16384\n"
            "#include \"stb_image.h\"\n"
        )
    endif()
    add_library(ikb_epub_third_party STATIC
        third_party/miniz.c
        "${IKB_STB_IMAGE_IMPL_C}"
    )
    target_include_directories(ikb_epub_third_party SYSTEM
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    )
    target_compile_definitions(ikb_epub_third_party
        PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES
    )
    target_compile_options(ikb_epub_third_party PRIVATE -w)
endif()

# CLI conversion, inspection, and zero-transcode merge tools
if(IKB_BUILD_TOOLS)
    add_executable(ikb-inspect tools/ikb_inspect.c)
    target_link_libraries(ikb-inspect PRIVATE ikb_port)
    target_compile_definitions(ikb-inspect PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(ikb-inspect PRIVATE ${IKB_STRICT_WARN_FLAGS})

    add_executable(ecdict2ikd tools/ecdict2ikd.c)
    target_link_libraries(ecdict2ikd PRIVATE ikb)
    target_compile_options(ecdict2ikd PRIVATE ${IKB_STRICT_WARN_FLAGS})

    add_executable(ikb-merge tools/ikb_merge.c)
    target_link_libraries(ikb-merge PRIVATE ikb_port)
    target_compile_definitions(ikb-merge PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(ikb-merge PRIVATE ${IKB_STRICT_WARN_FLAGS})

    find_package(Iconv QUIET)
    add_executable(txt2ikb tools/txt2ikb.c)
    target_link_libraries(txt2ikb PRIVATE ikb_port)
    if(Iconv_FOUND)
        target_link_libraries(txt2ikb PRIVATE Iconv::Iconv)
        target_compile_definitions(txt2ikb PRIVATE IKB_HAVE_ICONV=1)
    endif()
    target_compile_definitions(txt2ikb PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(txt2ikb PRIVATE ${IKB_STRICT_WARN_FLAGS})

    add_executable(epub2ikb tools/epub2ikb.c)
    target_link_libraries(epub2ikb PRIVATE ikb_port ikb_epub_third_party)
    target_compile_definitions(epub2ikb PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(epub2ikb PRIVATE ${IKB_STRICT_WARN_FLAGS})
endif()

# Unit tests & deterministic fuzz mutation corpus runners
if(IKB_BUILD_TESTS)
    enable_testing()

    find_path(IKB_SYSTEM_LZ4_INCLUDE_DIR
        NAMES lz4.h
        HINTS /opt/homebrew/include /opt/homebrew/opt/lz4/include /usr/local/include
    )
    find_library(IKB_SYSTEM_LZ4_LIBRARY
        NAMES lz4
        HINTS /opt/homebrew/lib /opt/homebrew/opt/lz4/lib /usr/local/lib
    )

    add_executable(test_codec tests/test_codec.c)
    target_link_libraries(test_codec PRIVATE ikb_port)
    target_compile_options(test_codec PRIVATE ${IKB_STRICT_WARN_FLAGS})
    if(IKB_SYSTEM_LZ4_INCLUDE_DIR AND IKB_SYSTEM_LZ4_LIBRARY)
        message(STATUS "Found system liblz4 for test_codec interop: ${IKB_SYSTEM_LZ4_LIBRARY}")
        target_compile_definitions(test_codec PRIVATE IKB_HAVE_SYSTEM_LZ4=1)
        target_include_directories(test_codec PRIVATE "${IKB_SYSTEM_LZ4_INCLUDE_DIR}")
        target_link_libraries(test_codec PRIVATE "${IKB_SYSTEM_LZ4_LIBRARY}")
    else()
        message(STATUS "System liblz4 not found; test_codec will run internal LZ4 tests only")
    endif()
    add_test(NAME test_codec COMMAND test_codec)

    add_executable(test_format tests/test_format.c)
    target_link_libraries(test_format PRIVATE ikb_port)
    target_compile_definitions(test_format PRIVATE
        _POSIX_C_SOURCE=200809L
        IKB_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/testdata"
    )
    if(IKB_BUILD_TOOLS)
        target_compile_definitions(test_format PRIVATE
            IKB_INSPECT_BIN="$<TARGET_FILE:ikb-inspect>"
            IKB_MERGE_BIN="$<TARGET_FILE:ikb-merge>"
        )
    endif()
    target_compile_options(test_format PRIVATE ${IKB_STRICT_WARN_FLAGS})
    add_test(NAME test_format COMMAND test_format)

    if(IKB_BUILD_TOOLS)
        set(IKB_STB_WRITE_IMPL_C "${CMAKE_CURRENT_BINARY_DIR}/ikb_stb_image_write_impl.c")
        if(NOT EXISTS "${IKB_STB_WRITE_IMPL_C}")
            file(WRITE "${IKB_STB_WRITE_IMPL_C}"
                "#define STB_IMAGE_WRITE_IMPLEMENTATION\n"
                "#include \"stb_image_write.h\"\n"
            )
        endif()
        add_library(ikb_test_stb_write STATIC "${IKB_STB_WRITE_IMPL_C}")
        target_include_directories(ikb_test_stb_write SYSTEM
            PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
        )
        target_compile_options(ikb_test_stb_write PRIVATE -w)

        add_executable(test_converters tests/test_converters.c)
        target_link_libraries(test_converters PRIVATE ikb_port ikb_epub_third_party ikb_test_stb_write)
        target_compile_definitions(test_converters PRIVATE
            _POSIX_C_SOURCE=200809L
            IKB_TXT2IKB_BIN="$<TARGET_FILE:txt2ikb>"
            IKB_EPUB2IKB_BIN="$<TARGET_FILE:epub2ikb>"
            IKB_INSPECT_BIN="$<TARGET_FILE:ikb-inspect>"
        )
        if(Iconv_FOUND)
            target_compile_definitions(test_converters PRIVATE IKB_HAVE_ICONV=1)
        endif()
        target_compile_options(test_converters PRIVATE ${IKB_STRICT_WARN_FLAGS})
        add_test(NAME test_converters COMMAND test_converters)

        add_executable(test_dict tests/test_dict.c)
        target_link_libraries(test_dict PRIVATE ikb)
        target_compile_options(test_dict PRIVATE ${IKB_STRICT_WARN_FLAGS})
        add_test(NAME make_dict COMMAND ecdict2ikd "${CMAKE_CURRENT_SOURCE_DIR}/tests/testdata/ecdict.csv" test.ikd --top 9000)
        add_test(NAME test_dict COMMAND test_dict test.ikd)
        set_tests_properties(make_dict PROPERTIES FIXTURES_SETUP dict)
        set_tests_properties(test_dict PROPERTIES FIXTURES_REQUIRED dict)
    endif()

    foreach(FUZZ_NAME IN ITEMS fuzz_codec fuzz_ikc fuzz_ikb)
        add_executable(${FUZZ_NAME}_runner
            tests/fuzz/${FUZZ_NAME}.c
            tests/fuzz/fuzz_runner.c
        )
        target_link_libraries(${FUZZ_NAME}_runner PRIVATE ikb_port)
        target_compile_definitions(${FUZZ_NAME}_runner PRIVATE
            _POSIX_C_SOURCE=200809L
            IKB_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/testdata"
        )
        target_compile_options(${FUZZ_NAME}_runner PRIVATE ${IKB_STRICT_WARN_FLAGS})
        add_test(NAME ${FUZZ_NAME} COMMAND ${FUZZ_NAME}_runner)
    endforeach()
endif()

if(IKB_FUZZ)
    foreach(FUZZ_NAME IN ITEMS fuzz_codec fuzz_ikc fuzz_ikb)
        add_executable(${FUZZ_NAME} tests/fuzz/${FUZZ_NAME}.c)
        target_link_libraries(${FUZZ_NAME} PRIVATE ikb_port)
        target_compile_options(${FUZZ_NAME} PRIVATE ${IKB_STRICT_WARN_FLAGS} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
        target_link_options(${FUZZ_NAME} PRIVATE -fsanitize=fuzzer,address,undefined)
    endforeach()
endif()
