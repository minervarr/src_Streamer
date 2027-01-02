cmake_minimum_required(VERSION 3.22)
project(streamer LANGUAGES C CXX)

# This repository holds no drawing code: the interface of each platform lives in its platform repository
# (src_linux_Streamer, src_windows_Streamer, src_android_Streamer), which embeds this one and links streamer_core.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# A bare `cmake -B build` used to configure with no CMAKE_BUILD_TYPE at all,
# which on single-config generators means *no* optimization flags — not Debug,
# not Release, just -O0 with no -g. Default to Release.
get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT CMAKE_BUILD_TYPE AND NOT _multi_config)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
                 Debug Release RelWithDebInfo MinSizeRel)
endif()

# ── Release optimization ────────────────────────────────────────────────────
# Everything here is set before the first add_subdirectory() so the vendored
# curl / sqlite3 / src_QobuzApi targets inherit it too: a download tool
# spends most of its cycles inside libcurl and the tag writer, not inside src/, so
# optimizing only our own translation units would miss the hot code.

# Whole-program optimization (GCC/Clang LTO, MSVC /GL+/LTCG): lets the linker
# inline and dead-strip across translation units instead of stopping at each
# object boundary. Read at target-creation time, hence before the targets
# exist. Costs link time; Release only.
#
# Not on Android: check_ipo_supported() probes the linker with a try_compile
# that cannot be told the ABI (it falls back to armeabi-v7a) and picks gold,
# which NDK 29 no longer ships LTO support for — so the probe always fails and
# just prints a scary, meaningless error. The engine already applies -flto=thin
# per translation unit on Android Release (platform/android/CMakeLists.txt), so
# nothing real is lost.
option(STREAMER_LTO "Link-time optimization for Release builds" ON)
if(STREAMER_LTO AND NOT ANDROID)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_why)
    if(_ipo_ok)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    else()
        message(STATUS "LTO unavailable, continuing without it: ${_ipo_why}")
    endif()
endif()

# Optional x86-64 psABI microarchitecture level (v2/v3/v4), "native", or any
# -march name the compiler knows (znver4, …). Empty (the default) keeps the
# generic x86-64 baseline: a v4 binary SIGILLs on a CPU without AVX-512, and
# -march=x86-64-v2/v3/v4 needs GCC 11+ / Clang 12+, so this is opt-in per
# build rather than something a plain configure turns on:
#   cmake -B build -DSTREAMER_ARCH_LEVEL=v3
# Appended to CMAKE_{C,CXX}_FLAGS rather than add_compile_options() so it
# survives into any nested cmake invocation that forwards those variables.
set(STREAMER_ARCH_LEVEL "" CACHE STRING
    "x86-64 target: v2/v3/v4 (psABI level), native, or an -march name. Empty = portable.")
if(STREAMER_ARCH_LEVEL AND NOT MSVC)
    if(STREAMER_ARCH_LEVEL MATCHES "^v[1234]$")
        set(_arch_flag "-march=x86-64-${STREAMER_ARCH_LEVEL}")
    else()
        set(_arch_flag "-march=${STREAMER_ARCH_LEVEL}")
    endif()
    include(CheckCXXCompilerFlag)
    # The result variable is cached, so it must be named after the flag being
    # tested — a fixed name would answer for -march=v3 on a later reconfigure
    # that asked for -march=nonsense and let the bad flag through.
    string(MAKE_C_IDENTIFIER "streamer_arch_ok_${_arch_flag}" _arch_flag_ok_var)
    check_cxx_compiler_flag("${_arch_flag}" ${_arch_flag_ok_var})
    if(NOT ${_arch_flag_ok_var})
        message(FATAL_ERROR "Compiler does not support ${_arch_flag} "
                            "(x86-64-v2/v3/v4 need GCC 11+ or Clang 12+). "
                            "Leave STREAMER_ARCH_LEVEL unset to build portably.")
    endif()
    string(APPEND CMAKE_C_FLAGS   " ${_arch_flag}")
    string(APPEND CMAKE_CXX_FLAGS " ${_arch_flag}")
elseif(STREAMER_ARCH_LEVEL AND MSVC)
    message(WARNING "STREAMER_ARCH_LEVEL is a GCC/Clang flag with no MSVC "
                    "equivalent (MSVC tops out at /arch:AVX2) — ignored.")
endif()

if(NOT MSVC)
    # CMake's Release default is only "-O3 -DNDEBUG". Add the rest: split every
    # function and variable into its own section so the linker can garbage
    # collect what LTO proved unreachable, and let the compiler assume no
    # symbol interposition (these are all static libraries linked into one
    # executable — nothing can be replaced at load time).
    add_compile_options(
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT APPLE)
        add_compile_options($<$<CONFIG:Release>:-fno-semantic-interposition>)
        # --gc-sections drops the collected sections; -O1 is the *linker's*
        # own optimization level (hash table layout etc.), unrelated to -O
        # for the compiler; --as-needed keeps DT_NEEDED down to what is used.
        add_link_options(
            $<$<CONFIG:Release>:LINKER:--gc-sections>
            $<$<CONFIG:Release>:LINKER:-O1>
            $<$<CONFIG:Release>:LINKER:--as-needed>
        )
    endif()
    if(WIN32)
        # Clang-on-MinGW (UCRT64) dynamically links libstdc++/libgcc_s_seh/
        # libwinpthread from the toolchain's own bin/ by default; that
        # directory isn't on a normal user's PATH, so streamer.exe /
        # streamer_gui.exe fail to start outside an MSYS2 shell with
        # missing-DLL errors. Link the runtime statically so the exe is
        # self-contained.
        add_link_options(-static-libgcc -static-libstdc++ -static)
    endif()
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY         "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG   "${CMAKE_BINARY_DIR}")

# Paths into Kobuzapi++ (submodule src_QobuzApi, folder named like its repository)
set(KOBUZAPI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/src_QobuzApi")

# ── bundled curl ───────────────────────────────────────────────────
# Desktop only. On Android, arc_net and arc_tag cross-compile their own curl
# (with mbedTLS, since the NDK ships no TLS and Android exposes no readable
# trust store) — see src_ArchiveEngine/net/CMakeLists.txt, whose `if(ANDROID)`
# branch is the supported path. Building the vendored copy here too would mean
# two curls in one link, so the whole block is skipped rather than adapted.
# Tagging (arc_tag) has no third-party dependency on any platform.
if(NOT ANDROID)

set(BUILD_CURL_EXE        OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS     OFF CACHE BOOL "" FORCE)
set(CURL_STATICLIB        ON  CACHE BOOL "" FORCE)
set(HTTP_ONLY             ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_LDAP     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_LDAPS    ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_TELNET   ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_DICT     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_FILE     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_TFTP     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_FTP      ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_IMAP     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_SMTP     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_POP3     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_GOPHER   ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_SMB      ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_RTSP     ON  CACHE BOOL "" FORCE)
set(CURL_DISABLE_MQTT     ON  CACHE BOOL "" FORCE)
if(WIN32)
    set(CURL_USE_SCHANNEL ON  CACHE BOOL "" FORCE)
    set(CURL_USE_OPENSSL  OFF CACHE BOOL "" FORCE)
    set(CURL_USE_MBEDTLS  OFF CACHE BOOL "" FORCE)
endif()
set(CURL_USE_LIBPSL       OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBSSH2      OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2           OFF CACHE BOOL "" FORCE)
set(CURL_ZLIB             OFF CACHE BOOL "" FORCE)
# Left on AUTO/ON by default, these get auto-detected via pkg-config on
# MSYS2/UCRT64 and resolve to *shared* import libraries even though curl
# itself is built static — the resulting streamer/streamer_gui executables
# end up dynamically linked against zlib1.dll, libnghttp2-*.dll,
# libbrotli*.dll, libzstd.dll (none of which ship next to the .exe or sit on
# a normal Windows PATH). Not needed: HTTP_ONLY is already on and the Qobuz
# client doesn't rely on HTTP/2 or these content encodings.
set(CURL_BROTLI           OFF CACHE BOOL "" FORCE)
set(CURL_ZSTD             OFF CACHE BOOL "" FORCE)
set(USE_NGHTTP2           OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/curl)

endif() # NOT ANDROID

# ── Kobuzapi++ (src_QobuzApi: kobuzapi_core, arc_util, arc_net, arc_tag) ─────
# The CURL::libcurl target above must exist before this — arc_net links against
# it directly instead of streamer re-implementing http.cc compilation itself.
add_subdirectory(${KOBUZAPI_ROOT} ${CMAKE_BINARY_DIR}/kobuzapi_core)

# ── FetchContent dependencies ────────────────────────────────────────────────
# (CLI11, which parses argv for the `streamer` command-line binary, is fetched by test_Streamer: the CLI is a
# developer tool and lives there.)
include(FetchContent)

FetchContent_Declare(tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG        v3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

# SQLite3 amalgamation (downloaded at configure time)
#
# DOWNLOAD_EXTRACT_TIMESTAMP only exists from CMake 3.24. Older CMake does not
# reject it — ExternalProject folds an unrecognised keyword into the *previous*
# one's value list, so URL silently becomes a three-entry list and the
# configure dies with "At least one entry of URL is a path (invalid in a
# list)". The NDK bundles CMake 3.22.1, which is how the Android build found
# this; desktop never hit it.
set(_sqlite_fc_extra "")
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set(_sqlite_fc_extra DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()
FetchContent_Declare(sqlite3_amalg
    URL https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip
    ${_sqlite_fc_extra}
)
FetchContent_MakeAvailable(sqlite3_amalg)
add_library(sqlite3_lib STATIC ${sqlite3_amalg_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3_lib PUBLIC ${sqlite3_amalg_SOURCE_DIR})
target_compile_definitions(sqlite3_lib PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_DEFAULT_MEMSTATUS=0
)

# ── streamer_core (backend logic shared by the GUI and the developer CLI) ─────────────
add_library(streamer_core STATIC
    src/account_pool.cpp
    src/backup.cpp
    src/config.cpp
    src/history.cpp
    src/library.cpp
    src/download.cpp
    src/search.cpp
    src/duration.cpp
    src/query_dsl.cc
    src/selection_summary.cpp
    src/recent_searches.cpp
    src/ui_text.cpp
    src/download_queue.cpp
    src/app_actions.cpp
    src/search_controller.cc
    src/library_controller.cc
    src/settings_controller.cc
    src/inspect.cpp
    src/url.cpp
    src/i18n.cpp
    src/service_factory.cpp
    src/library_store.cc
)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" STREAMER_VERSION LIMIT_COUNT 1)
if(NOT STREAMER_VERSION)
    set(STREAMER_VERSION "0.1.0")
endif()
target_compile_definitions(streamer_core PRIVATE STREAMER_VERSION="${STREAMER_VERSION}")
target_include_directories(streamer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(streamer_core PUBLIC
    kobuzapi_core
    sqlite3_lib
    tomlplusplus::tomlplusplus
)
if(WIN32)
    target_link_libraries(streamer_core PUBLIC ws2_32 wldap32 crypt32 normaliz)
endif()
if(MSVC)
    # /O2 /Ob2 were unconditional here, so a Debug build was compiled
    # optimized and single-stepped through inlined-away code. Config-guarded.
    target_compile_options(streamer_core PRIVATE /MP /W3 /utf-8
        $<$<CONFIG:Release>:/O2> $<$<CONFIG:Release>:/Ob2>
        $<$<CONFIG:Release>:/arch:AVX2>)
endif()

# The `streamer` command-line executable (developer CLI) is built by test_Streamer/cli.
