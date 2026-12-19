# ThirdPartyCodecs.cmake
# FetchContent static compression libraries for WinXNU fs_images.
# All third-party targets compile with warnings disabled (/W0, no /WX on MSVC).

include(FetchContent)

function(winxnu_silence_third_party_warnings target_name)
    if(TARGET ${target_name})
        if(MSVC)
            target_compile_options(${target_name} PRIVATE /W0 /WX-)
        else()
            target_compile_options(${target_name} PRIVATE -w)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# zlib 1.3.1 (static)
# ---------------------------------------------------------------------------
set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    winxnu_zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(winxnu_zlib)

if(TARGET zlibstatic)
    winxnu_silence_third_party_warnings(zlibstatic)
    if(NOT TARGET winxnu::zlib)
        add_library(winxnu::zlib ALIAS zlibstatic)
    endif()
elseif(TARGET zlib)
    winxnu_silence_third_party_warnings(zlib)
    if(NOT TARGET winxnu::zlib)
        add_library(winxnu::zlib ALIAS zlib)
    endif()
endif()
winxnu_silence_third_party_warnings(zlib)

# ---------------------------------------------------------------------------
# bzip2 1.0.8 (minimal static library)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    winxnu_bzip2
    GIT_REPOSITORY https://sourceware.org/git/bzip2.git
    GIT_TAG        bzip2-1.0.8
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  __winxnu_no_cmakelists__
)
FetchContent_MakeAvailable(winxnu_bzip2)

if(NOT TARGET winxnu_bzip2_static)
    add_library(winxnu_bzip2_static STATIC
        ${winxnu_bzip2_SOURCE_DIR}/blocksort.c
        ${winxnu_bzip2_SOURCE_DIR}/huffman.c
        ${winxnu_bzip2_SOURCE_DIR}/crctable.c
        ${winxnu_bzip2_SOURCE_DIR}/randtable.c
        ${winxnu_bzip2_SOURCE_DIR}/compress.c
        ${winxnu_bzip2_SOURCE_DIR}/decompress.c
        ${winxnu_bzip2_SOURCE_DIR}/bzlib.c
    )
    target_include_directories(winxnu_bzip2_static PUBLIC ${winxnu_bzip2_SOURCE_DIR})
    target_compile_definitions(winxnu_bzip2_static PRIVATE BZ_NO_STDIO)
    winxnu_silence_third_party_warnings(winxnu_bzip2_static)
    add_library(winxnu::bzip2 ALIAS winxnu_bzip2_static)
endif()

# ---------------------------------------------------------------------------
# liblzma / xz 5.6.3 (static, no tools, no NLS)
# ---------------------------------------------------------------------------
set(XZ_NLS OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_XZ OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_XZDEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMADEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMAINFO OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_SCRIPTS OFF CACHE BOOL "" FORCE)
set(XZ_DOC OFF CACHE BOOL "" FORCE)
set(XZ_DOXYGEN OFF CACHE BOOL "" FORCE)
set(XZ_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(XZ_SMALL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    winxnu_xz
    GIT_REPOSITORY https://github.com/tukaani-project/xz.git
    GIT_TAG        v5.6.3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(winxnu_xz)

if(TARGET liblzma)
    winxnu_silence_third_party_warnings(liblzma)
    if(NOT TARGET winxnu_lzma_iface)
        add_library(winxnu_lzma_iface INTERFACE)
        target_link_libraries(winxnu_lzma_iface INTERFACE liblzma)
        target_compile_definitions(winxnu_lzma_iface INTERFACE LZMA_API_STATIC)
        target_include_directories(winxnu_lzma_iface INTERFACE
            $<BUILD_INTERFACE:${winxnu_xz_SOURCE_DIR}/src/liblzma/api>
        )
        add_library(winxnu::lzma ALIAS winxnu_lzma_iface)
    endif()
endif()

# ---------------------------------------------------------------------------
# Apple LZFSE (static)
# ---------------------------------------------------------------------------
set(LZFSE_DISABLE_TESTS ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    winxnu_lzfse
    GIT_REPOSITORY https://github.com/lzfse/lzfse.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  __winxnu_no_cmakelists__
)
FetchContent_MakeAvailable(winxnu_lzfse)

if(NOT TARGET winxnu_lzfse_static)
    add_library(winxnu_lzfse_static STATIC
        ${winxnu_lzfse_SOURCE_DIR}/src/lzfse_encode.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzfse_encode_base.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzfse_decode.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzfse_decode_base.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzvn_encode_base.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzvn_decode_base.c
        ${winxnu_lzfse_SOURCE_DIR}/src/lzfse_fse.c
    )
    target_include_directories(winxnu_lzfse_static PUBLIC ${winxnu_lzfse_SOURCE_DIR}/src)
    winxnu_silence_third_party_warnings(winxnu_lzfse_static)
    add_library(winxnu::lzfse ALIAS winxnu_lzfse_static)
endif()
