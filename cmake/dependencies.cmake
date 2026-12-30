CPMAddPackage(URI "gh:zyantific/zydis#4dccded0896c210b605fad30e14548870aa27ff3" # master, 2026-12-15
    OPTIONS
    "ZYDIS_FEATURE_ENCODER OFF"
    "ZYDIS_BUILD_EXAMPLES OFF"
    "ZYDIS_BUILD_TOOLS OFF"
    "ZYDIS_BUILD_DOXYGEN OFF"
    "ZYDIS_BUILD_TESTS OFF")

CPMAddPackage(URI "gh:avaneev/r8brain-free-src#9ca64dacf35ef633d7648cfaa8e82fd0ca8e41d6" # 7.7
    NAME r8brain
    DOWNLOAD_ONLY YES)
add_library(r8brain INTERFACE)
target_include_directories(r8brain SYSTEM INTERFACE "${r8brain_SOURCE_DIR}")

CPMAddPackage(URI "gh:simdutf/simdutf#63c6779587cefaf043442fb248c594b71557336c" # v9.6.0
    OPTIONS
    "SIMDUTF_TESTS OFF"
    "SIMDUTF_TOOLS OFF"
    "SIMDUTF_ICONV OFF")
# Leave out what the plugin doesn't use, since that's most of its size. Its header has to see these too.
target_compile_definitions(simdutf PUBLIC
    SIMDUTF_FEATURE_BASE64=0
    SIMDUTF_FEATURE_DETECT_ENCODING=0
    SIMDUTF_FEATURE_LATIN1=0)

CPMAddPackage(URI "gh:taocpp/PEGTL#cf639f7f4ee125f68e1ccfba8d99ebc0de57b9fe") # 3.2.7

# Only download vdf-parser, since its CMake file adds a target named `test`, which isn't allowed together with CTest.
CPMAddPackage(URI "gh:cursey/vdf-parser#75368b81d3f4d1b9793e1643a3d7bd054da1b9d6" # master
    NAME vdf_parser
    DOWNLOAD_ONLY YES)
add_library(vdf_parser INTERFACE)
target_include_directories(vdf_parser SYSTEM INTERFACE "${vdf_parser_SOURCE_DIR}")
target_link_libraries(vdf_parser INTERFACE taocpp::pegtl)

if (SOURCE_DSP_BUILD_CLAP)
    CPMAddPackage(URI "gh:free-audio/clap#ca1b43ee2b4f381e94e4170e622d60b92108b128" # 1.2.8
        DOWNLOAD_ONLY YES)
endif ()

CPMAddPackage(URI "gh:steinbergmedia/vst3sdk#3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96" # v3.8.1_build_84
    GIT_SUBMODULES base cmake pluginterfaces public.sdk vstgui4
    GIT_SUBMODULES_RECURSE FALSE
    DOWNLOAD_ONLY YES)

# The VST3 SDK gives every Windows compiler MSVC flags, even when it isn't MSVC. The patch fixes that and leaves out VSTGUI's standalone library, which
# we don't use.
find_package(Git REQUIRED)
set(VST3SDK_PATCH "${CMAKE_CURRENT_LIST_DIR}/patches/vst3sdk-clang-gnu.patch")
execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${vst3sdk_SOURCE_DIR}/cmake" apply --reverse --check "${VST3SDK_PATCH}"
    RESULT_VARIABLE VST3SDK_UNPATCHED
    OUTPUT_QUIET ERROR_QUIET)
if (VST3SDK_UNPATCHED)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${vst3sdk_SOURCE_DIR}/cmake" apply "${VST3SDK_PATCH}"
        COMMAND_ERROR_IS_FATAL ANY)
endif ()

# These can't be `OPTIONS` above. CPM ignores those with `DOWNLOAD_ONLY`, and `smtg_add_vst3plugin` reads some of these from our own scope.
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF)
set(SMTG_ENABLE_VSTGUI_SUPPORT ON)
set(SMTG_RUN_VST_VALIDATOR OFF)
set(SMTG_CREATE_MODULE_INFO OFF)
# This would link the build into the system VST3 folder and ask for admin rights.
set(SMTG_CREATE_PLUGIN_LINK OFF)
set(SMTG_CREATE_BUNDLE_FOR_WINDOWS ON)
# VSTGUI would use a copy of Expat that's installed on the PC instead of its own.
set(CMAKE_DISABLE_FIND_PACKAGE_EXPAT ON)

add_subdirectory("${vst3sdk_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/vst3sdk" EXCLUDE_FROM_ALL SYSTEM)
list(APPEND CMAKE_MODULE_PATH "${vst3sdk_SOURCE_DIR}/cmake/modules")
include(SMTG_AddVST3Library)
# `smtg_add_vst3plugin` leaves out the DLL entry point without this.
set(public_sdk_SOURCE_DIR "${vst3sdk_SOURCE_DIR}/public.sdk")

if (SOURCE_DSP_BUILD_TESTS)
    CPMAddPackage(URI "gh:google/googletest#063de7e9578f82b369302001269680b4b1553359" # v1.18.0
        OPTIONS
        "INSTALL_GTEST OFF"
        "BUILD_GMOCK OFF")
endif ()

# Opens the plugin editor without a DAW. It's added on its own because the VST3 SDK's other hosting samples don't configure with clang on Windows.
set(SDK_ROOT "${vst3sdk_SOURCE_DIR}")
set(SDK_IDE_HOSTING_EXAMPLES_FOLDER FOLDER "Hosting-Examples")
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES ON)
add_subdirectory("${vst3sdk_SOURCE_DIR}/public.sdk/samples/vst-hosting/editorhost" "${CMAKE_BINARY_DIR}/vst3sdk/editorhost" EXCLUDE_FROM_ALL SYSTEM)
set_target_properties(editorhost PROPERTIES WIN32_EXECUTABLE ON)
