cmake_minimum_required(VERSION 3.22)
project(Rerolls VERSION 1.5.0 LANGUAGES C CXX)

if(NOT ANDROID)
    message(FATAL_ERROR "Rerolls must be built with the Android NDK toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(FETCHCONTENT_QUIET OFF)

include(FetchContent)

# Use the same pinned preloader release as the previous Xmake build.
FetchContent_Declare(
    preloader_android
    URL https://github.com/LiteLDev/preloader-android/archive/refs/tags/0.2.3.tar.gz
    URL_HASH SHA256=1794d67defd98c583e09ea738af1476082a3a4d76cc9e85c5eab3843e3a88f7f
)
FetchContent_MakeAvailable(preloader_android)

FetchContent_Declare(
    entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG v3.16.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(entt)

file(GLOB_RECURSE REROLLS_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

add_library(Rerolls SHARED ${REROLLS_SOURCES})
set_target_properties(Rerolls PROPERTIES
    OUTPUT_NAME Rerolls
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)

target_include_directories(Rerolls PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(Rerolls PRIVATE Rerolls_VERSION="1.5.0")

target_compile_options(Rerolls PRIVATE
    -Oz
    -flto=thin
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -ffunction-sections
    -fdata-sections
    -fno-semantic-interposition
    -fno-ident
    -fno-rtti
    -fomit-frame-pointer
    -fdeclspec
    -Wno-unused-parameter
)

target_link_options(Rerolls PRIVATE
    -flto=thin
    -Wl,-z,max-page-size=16384
    -Wl,--gc-sections
    -Wl,--icf=safe
    -Wl,--as-needed
    -Wl,--lto-O2
    -Wl,--strip-all
    -Wl,-z,relro
    -Wl,-z,now
    -Wl,--pack-dyn-relocs=android
)

target_link_libraries(Rerolls PRIVATE
    preloader
    nlohmann_json::nlohmann_json
    Boost::pfr
    magic_enum::magic_enum
    fmt::fmt
    lunasvg::lunasvg
    EnTT::EnTT
    dl
    android
    log
)
