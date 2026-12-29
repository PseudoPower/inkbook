cmake_minimum_required(VERSION 3.16)

# ---------------------------------------------------------------------------
# ESP-IDF component mode: compile ONLY libs/ikb/src (and libs/reader/src when
# CONFIG_INKBOOK_WITH_READER is enabled and present). Excludes port/, tools/,
# apps/, tests/, and third_party/.
# ---------------------------------------------------------------------------
if(ESP_PLATFORM)
    file(GLOB IKB_COMPONENT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/src/*.c")
    set(INKBOOK_SRCS ${IKB_COMPONENT_SRCS})
    set(INKBOOK_INCLUDE_DIRS "libs/ikb/include")

    if(CONFIG_INKBOOK_WITH_READER)
        file(GLOB READER_COMPONENT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/libs/reader/src/*.c")
        if(READER_COMPONENT_SRCS)
            list(APPEND INKBOOK_SRCS ${READER_COMPONENT_SRCS})
            list(APPEND INKBOOK_INCLUDE_DIRS "libs/reader/include")
        endif()
    endif()

    idf_component_register(
        SRCS ${INKBOOK_SRCS}
        INCLUDE_DIRS ${INKBOOK_INCLUDE_DIRS}
    )
    set_property(TARGET ${COMPONENT_LIB} PROPERTY C_STANDARD 11)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wshadow)
    return()
endif()

# ---------------------------------------------------------------------------
# Desktop / POSIX standalone mode
# ---------------------------------------------------------------------------
project(inkbook VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(IKB_BUILD_TOOLS "Build InkBook CLI tools" ON)
option(IKB_BUILD_APPS  "Build InkBook reference reader apps" ON)
option(IKB_BUILD_TESTS "Build InkBook unit and mutation tests" ON)
option(IKB_SANITIZE    "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(IKB_FUZZ        "Build native libFuzzer targets (-fsanitize=fuzzer,address,undefined)" OFF)

set(IKB_STRICT_WARN_FLAGS
    -Wall
    -Wextra
    -Werror
    -Wpedantic
    -Wshadow
)

if(IKB_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
endif()

# Layer 1 core: pure C11, ZERO external or OS dependencies
add_library(ikb STATIC
    libs/ikb/src/ikb_crc32.c
    libs/ikb/src/ikb_packbits.c
    libs/ikb/src/ikb_lz4.c
    libs/ikb/src/ikb_pixel.c
    libs/ikb/src/ikb_chapter.c
    libs/ikb/src/ikb_book.c
)
target_include_directories(ikb
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/src"
)
target_compile_options(ikb PRIVATE ${IKB_STRICT_WARN_FLAGS} -Wconversion)
if(NOT IKB_SANITIZE AND NOT IKB_FUZZ)
    target_compile_options(ikb PRIVATE -Wframe-larger-than=512)
endif()

# Layer 2 core: pure C11, ZERO external or OS dependencies (depends ONLY on ikb)
add_library(reader STATIC
    libs/reader/src/rd_utf8.c
    libs/reader/src/rd_linebreak.c
    libs/reader/src/rd_shape.c
    libs/reader/src/rd_layout.c
    libs/reader/src/rd_raster.c
    libs/reader/src/rd_source_ikb.c
    libs/reader/src/rd_session.c
)
target_include_directories(reader
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/libs/reader/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libs/reader/src"
)
target_link_libraries(reader PUBLIC ikb)
target_compile_options(reader PRIVATE ${IKB_STRICT_WARN_FLAGS} -Wconversion)
if(NOT IKB_SANITIZE AND NOT IKB_FUZZ)
    target_compile_options(reader PRIVATE -Wframe-larger-than=512)
endif()

# Optional POSIX / stdio platform adapter (not part of ESP-IDF build)
add_library(ikb_port STATIC
    libs/ikb/port/ikb_stdio.c
)
target_include_directories(ikb_port
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/libs/ikb/port"
)
target_link_libraries(ikb_port PUBLIC ikb)
target_compile_definitions(ikb_port PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(ikb_port PRIVATE ${IKB_STRICT_WARN_FLAGS})

# Layer 3a reference font & image adapters (apps/reader)
find_library(IKB_MATH_LIB m)
add_library(reader_app_adapters STATIC
    apps/reader/font_builtin.c
    apps/reader/font_ttf.c
    apps/reader/image_stb.c
)
target_include_directories(reader_app_adapters
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/apps/reader"
)
target_include_directories(reader_app_adapters SYSTEM
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)
target_link_libraries(reader_app_adapters PUBLIC reader ikb_port)
if(IKB_MATH_LIB)
    target_link_libraries(reader_app_adapters PUBLIC "${IKB_MATH_LIB}")
endif()
target_compile_options(reader_app_adapters PRIVATE ${IKB_STRICT_WARN_FLAGS})

if(IKB_BUILD_APPS)
    add_executable(ikb-render apps/reader/main_render.c)
    target_include_directories(ikb-render SYSTEM
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    )
    target_link_libraries(ikb-render PRIVATE reader_app_adapters)
    target_compile_definitions(ikb-render PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(ikb-render PRIVATE ${IKB_STRICT_WARN_FLAGS})

    # Optional SDL2 desktop E-Ink simulator (design.md §2.3, §9.2)
    find_package(SDL2 QUIET)
    if(NOT SDL2_FOUND)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(SDL2 QUIET sdl2)
        endif()
    endif()

    if(SDL2_FOUND)
        add_executable(ikb-reader apps/reader/main_sdl.c)
        target_link_libraries(ikb-reader PRIVATE reader_app_adapters)
        if(TARGET SDL2::SDL2main)
            target_link_libraries(ikb-reader PRIVATE SDL2::SDL2main)
        endif()
        if(TARGET SDL2::SDL2)
            target_link_libraries(ikb-reader PRIVATE SDL2::SDL2)
        else()
            target_include_directories(ikb-reader SYSTEM PRIVATE ${SDL2_INCLUDE_DIRS})
            foreach(_sdl_inc IN LISTS SDL2_INCLUDE_DIRS)
                if(EXISTS "${_sdl_inc}/SDL2/SDL.h")
                    target_include_directories(ikb-reader SYSTEM PRIVATE "${_sdl_inc}/SDL2")
                endif()
            endforeach()
            if(SDL2_LIBRARY_DIRS)
                target_link_directories(ikb-reader PRIVATE ${SDL2_LIBRARY_DIRS})
            endif()
            target_link_libraries(ikb-reader PRIVATE ${SDL2_LIBRARIES})
        endif()
        target_compile_definitions(ikb-reader PRIVATE _POSIX_C_SOURCE=200809L)
        target_compile_options(ikb-reader PRIVATE ${IKB_STRICT_WARN_FLAGS})
    else()
        message(STATUS "SDL2 not found; skipping ikb-reader window binary")
    endif()
endif()

# Third-party ZIP + image decoder translation unit (used ONLY by epub2ikb & converter tests;
# warnings suppressed ONLY on third_party code while tools/ & tests/ keep strict -Werror)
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

# Layer 3b CLI tools
if(IKB_BUILD_TOOLS)
    add_executable(ikb-inspect tools/ikb_inspect.c)
    target_link_libraries(ikb-inspect PRIVATE ikb_port)
    target_compile_definitions(ikb-inspect PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(ikb-inspect PRIVATE ${IKB_STRICT_WARN_FLAGS})

    add_executable(ikb-merge tools/ikb_merge.c)
    target_link_libraries(ikb-merge PRIVATE ikb_port)
    target_compile_definitions(ikb-merge PRIVATE _POSIX_C_SOURCE=200809L)
    target_compile_options(ikb-merge PRIVATE ${IKB_STRICT_WARN_FLAGS})

    # Zero third_party dependency: links ONLY ikb_port (plus optional OS POSIX iconv for GB18030/GBK TXT)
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

    # Optional system liblz4 probe ONLY for test_codec cross-verification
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

    add_executable(test_reader tests/test_reader.c)
    target_include_directories(test_reader SYSTEM
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    )
    target_link_libraries(test_reader PRIVATE reader_app_adapters)
    target_compile_definitions(test_reader PRIVATE
        _POSIX_C_SOURCE=200809L
        IKB_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/testdata"
    )
    if(IKB_BUILD_APPS)
        target_compile_definitions(test_reader PRIVATE
            IKB_RENDER_BIN="$<TARGET_FILE:ikb-render>"
        )
    endif()
    target_compile_options(test_reader PRIVATE ${IKB_STRICT_WARN_FLAGS})
    add_test(NAME test_reader COMMAND test_reader)

    add_executable(test_sdl_reader
        apps/reader/main_sdl.c
        tests/test_sdl_reader.c
    )
    target_include_directories(test_sdl_reader PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdl_stub"
    )
    target_link_libraries(test_sdl_reader PRIVATE reader_app_adapters)
    target_compile_definitions(test_sdl_reader PRIVATE
        _POSIX_C_SOURCE=200809L
        IKB_SDL_TEST_ENTRY=1
        IKB_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/testdata"
    )
    target_compile_options(test_sdl_reader PRIVATE ${IKB_STRICT_WARN_FLAGS})
    add_test(NAME test_sdl_reader COMMAND test_sdl_reader)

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
    endif()

    # Standalone deterministic mutation fuzz runners (always runnable under ctest & ASan/UBSan)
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

# Native libFuzzer targets (when toolchain provides libclang_rt.fuzzer)
if(IKB_FUZZ)
    foreach(FUZZ_NAME IN ITEMS fuzz_codec fuzz_ikc fuzz_ikb)
        add_executable(${FUZZ_NAME} tests/fuzz/${FUZZ_NAME}.c)
        target_link_libraries(${FUZZ_NAME} PRIVATE ikb_port)
        target_compile_options(${FUZZ_NAME} PRIVATE ${IKB_STRICT_WARN_FLAGS} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
        target_link_options(${FUZZ_NAME} PRIVATE -fsanitize=fuzzer,address,undefined)
    endforeach()
endif()
