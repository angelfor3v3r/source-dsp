cmake_minimum_required(VERSION 3.30)

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "source-dsp: in-source builds aren't supported. Run `cmake --preset windows-x64-release`.")
endif ()

# The VST3 SDK doesn't configure without a version. The real one comes from git, see `cmake/generate_version.cmake`.
project(source-dsp VERSION 0.0.0 HOMEPAGE_URL "https://github.com/angelfor3v3r/source-dsp" LANGUAGES C CXX)

if (NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "source-dsp: only Windows x64 is supported")
endif ()

if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    message(FATAL_ERROR "source-dsp: use clang/clang++, not MSVC or clang-cl")
endif ()

option(SOURCE_DSP_BUILD_CLAP "Build the CLAP next to the VST3" ON)
option(SOURCE_DSP_BUILD_TESTS "Build the unit tests" OFF)

# CI always uses the same compiler. A newer one could have new warnings, and those shouldn't break anyone's build.
if (DEFINED ENV{CI})
    set(SOURCE_DSP_WERROR_DEFAULT ON)
else ()
    set(SOURCE_DSP_WERROR_DEFAULT OFF)
endif ()

option(SOURCE_DSP_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ${SOURCE_DSP_WERROR_DEFAULT})

set(SOURCE_DSP_WARNING_FLAGS -Wall -Wextra -Wshadow -Wpedantic)

if (SOURCE_DSP_WARNINGS_AS_ERRORS)
    list(APPEND SOURCE_DSP_WARNING_FLAGS -Werror)
endif ()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Link the C++ runtime statically, so nobody has to install it. This has to be set before the dependencies.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Error messages in the dependencies have the path of their source file, so this leaves the folder out.
add_compile_options("-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cmake")
include(CPM)
include(dependencies)

function(source_dsp_apply_common_config target)
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE ${SOURCE_DSP_WARNING_FLAGS})
    target_include_directories(${target} PRIVATE src)
endfunction()

# CMake can only build for 32-bit or 64-bit at a time, so this calls the compiler for the 32-bit programs. Extra arguments go to the compiler.
function(source_dsp_add_32_bit output source)
    get_filename_component(directory "${output}" DIRECTORY)
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${directory}"
        # In a Visual Studio prompt, this has the 64-bit libraries.
        COMMAND "${CMAKE_COMMAND}" -E env --unset=LIB
            "${CMAKE_CXX_COMPILER}" --target=i686-pc-windows-msvc -std=c++23 -O2 ${SOURCE_DSP_WARNING_FLAGS}
            -DNOMINMAX -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -D_MT -Xclang --dependent-lib=libcmt
            "-I${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/${source}"
            -MMD -MT "${output}" -MF "${output}.d" -fuse-ld=lld ${ARGN} -o "${output}"
        DEPENDS "${source}"
        # The headers it includes.
        DEPFILE "${output}.d"
        COMMENT "Building ${source} for 32-bit"
        VERBATIM)
endfunction()

# Half-Life is 32-bit, so this program that loads its engine has to be too.
set(SOURCE_DSP_GOLDSRC_HELPER "${CMAKE_CURRENT_BINARY_DIR}/generated/goldsrc_helper.exe")
source_dsp_add_32_bit("${SOURCE_DSP_GOLDSRC_HELPER}" src/goldsrc_helper/main.cpp -Wl,/subsystem:windows -lavrt)

add_library(source_dsp_engine STATIC
    "${SOURCE_DSP_GOLDSRC_HELPER}"
    src/engine/active_random.cpp
    src/engine/active_random.hpp
    src/engine/decoder.cpp
    src/engine/decoder.hpp
    src/engine/engine.cpp
    src/engine/engine.hpp
    src/engine/graph_file.cpp
    src/engine/graph_file.hpp
    src/engine/library.cpp
    src/engine/library.hpp
    src/engine/pe_image.cpp
    src/engine/pe_image.hpp
    src/engine/preset_chain.hpp
    src/engine/preset_file.cpp
    src/engine/preset_file.hpp
    src/engine/recording.cpp
    src/engine/recording.hpp
    src/engine/room_code.cpp
    src/engine/room_code.hpp
    src/engine/room_process.cpp
    src/engine/room_process.hpp
    src/engine/source2_types.hpp
    src/engine/source_types.hpp
    src/engine/steam.cpp
    src/engine/steam.hpp
    src/engine/vmix.cpp
    src/engine/vmix.hpp
    src/engine/voice_codec.cpp
    src/engine/voice_codec.hpp
    src/engine/vpk.cpp
    src/engine/vpk.hpp
    src/goldsrc_helper/goldsrc_types.hpp
    src/goldsrc_helper/protocol.hpp
    src/utility.cpp
    src/utility.hpp)
source_dsp_apply_common_config(source_dsp_engine)
target_include_directories(source_dsp_engine PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_source_files_properties(src/engine/room_process.cpp PROPERTIES OBJECT_DEPENDS "${SOURCE_DSP_GOLDSRC_HELPER}")
# Only for its JSON reader, which is in a header.
target_include_directories(source_dsp_engine SYSTEM PRIVATE "${vst3sdk_SOURCE_DIR}")
target_link_libraries(source_dsp_engine PUBLIC Zydis::Zydis PRIVATE advapi32 simdutf::simdutf vdf_parser)

add_library(source_dsp_effect STATIC
    src/effect/block.hpp
    src/effect/catalog.cpp
    src/effect/catalog.hpp
    src/effect/chain_builder.cpp
    src/effect/chain_builder.hpp
    src/effect/delay.cpp
    src/effect/delay.hpp
    src/effect/effect.cpp
    src/effect/effect.hpp
    src/effect/effect_order.hpp
    src/effect/effect_unit.cpp
    src/effect/effect_unit.hpp
    src/effect/fading_chain.cpp
    src/effect/fading_chain.hpp
    src/effect/fading_slot.cpp
    src/effect/fading_slot.hpp
    src/effect/filter.cpp
    src/effect/filter.hpp
    src/effect/input_history.cpp
    src/effect/input_history.hpp
    src/effect/low_rates.cpp
    src/effect/low_rates.hpp
    src/effect/preset_values.cpp
    src/effect/preset_values.hpp
    src/effect/presets.hpp
    src/effect/quality.cpp
    src/effect/quality.hpp
    src/effect/rack.cpp
    src/effect/rack.hpp
    src/effect/room_chain.cpp
    src/effect/room_chain.hpp
    src/effect/tremolo.cpp
    src/effect/tremolo.hpp
    src/effect/voice.cpp
    src/effect/voice.hpp)
source_dsp_apply_common_config(source_dsp_effect)
target_link_libraries(source_dsp_effect PUBLIC source_dsp_engine r8brain)

# What the VST3 and the CLAP share.
add_library(source_dsp_plugin STATIC
    src/plugin/change_checker.cpp
    src/plugin/change_checker.hpp
    src/plugin/controller.cpp
    src/plugin/controller.hpp
    src/plugin/display_view.cpp
    src/plugin/display_view.hpp
    src/plugin/drag_list.cpp
    src/plugin/drag_list.hpp
    src/plugin/frame_timer.cpp
    src/plugin/frame_timer.hpp
    src/plugin/games_page.cpp
    src/plugin/games_page.hpp
    src/plugin/history.cpp
    src/plugin/history.hpp
    src/plugin/menu_theme.cpp
    src/plugin/menu_theme.hpp
    src/plugin/parameter_types.cpp
    src/plugin/parameter_types.hpp
    src/plugin/parameters.cpp
    src/plugin/parameters.hpp
    src/plugin/preset_list.cpp
    src/plugin/preset_list.hpp
    src/plugin/processor.cpp
    src/plugin/processor.hpp
    src/plugin/smooth_scroll_view.cpp
    src/plugin/smooth_scroll_view.hpp
    src/plugin/spectrum.cpp
    src/plugin/spectrum.hpp
    src/plugin/steam_controls.cpp
    src/plugin/steam_controls.hpp
    src/plugin/theme.cpp
    src/plugin/theme.hpp
    src/plugin/user_presets.cpp
    src/plugin/user_presets.hpp
    "${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp")
source_dsp_apply_common_config(source_dsp_plugin)
target_link_libraries(source_dsp_plugin PUBLIC source_dsp_effect sdk vstgui_support comctl32 comdlg32 dwmapi gdi32 ole32 shell32 uxtheme)

add_custom_target(source_dsp_version
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/version.hpp"
    COMMAND "${CMAKE_COMMAND}"
        "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in"
        "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/generated/version.hpp"
        "-DREPOSITORY_URL=${PROJECT_HOMEPAGE_URL}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_version.cmake"
    COMMENT "Checking the version"
    VERBATIM)
add_dependencies(source_dsp_plugin source_dsp_version)
target_include_directories(source_dsp_plugin PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")

smtg_add_vst3plugin(source-dsp src/plugin/vst3.cpp)
source_dsp_apply_common_config(source-dsp)
target_link_libraries(source-dsp PRIVATE source_dsp_plugin)

# The VST3 SDK only fills the bundle for multi-config generators, so do it here for Ninja. VSTGUI loads the editor from Contents/Resources.
set(SOURCE_DSP_EDITOR "${CMAKE_CURRENT_SOURCE_DIR}/resource/editor.uidesc")
get_target_property(SOURCE_DSP_BUNDLE source-dsp SMTG_PLUGIN_PACKAGE_PATH)
# Run the copy below even when only the editor changed.
set_target_properties(source-dsp PROPERTIES LINK_DEPENDS "${SOURCE_DSP_EDITOR}")
add_custom_command(TARGET source-dsp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SOURCE_DSP_BUNDLE}/Contents/x86_64-win" "${SOURCE_DSP_BUNDLE}/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SOURCE_DSP_EDITOR}" "${SOURCE_DSP_BUNDLE}/Contents/Resources/editor.uidesc"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:source-dsp>" "${SOURCE_DSP_BUNDLE}/Contents/x86_64-win/source-dsp.vst3"
    VERBATIM)

if (SOURCE_DSP_BUILD_CLAP)
    add_library(source-dsp-clap MODULE
        resource/editor.rc
        src/plugin/clap.cpp
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp"
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/main/dllmain.cpp")
    source_dsp_apply_common_config(source-dsp-clap)
    target_link_libraries(source-dsp-clap PRIVATE source_dsp_plugin sdk_hosting)
    target_include_directories(source-dsp-clap SYSTEM PRIVATE "${clap_SOURCE_DIR}/include")
    set_target_properties(source-dsp-clap PROPERTIES
        PREFIX ""
        OUTPUT_NAME source-dsp
        SUFFIX .clap
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/CLAP")
    # Nothing else tells Ninja that the layout is inside of the resource file.
    set_source_files_properties(resource/editor.rc PROPERTIES OBJECT_DEPENDS "${SOURCE_DSP_EDITOR}")
endif ()

if (SOURCE_DSP_BUILD_TESTS)
    enable_testing()
    include(GoogleTest)
    set(SOURCE_DSP_SCANNED_DLL "${CMAKE_CURRENT_BINARY_DIR}/generated/scanned_dll.dll")
    source_dsp_add_32_bit("${SOURCE_DSP_SCANNED_DLL}" test/scanned_dll.cpp -shared)
    add_executable(source_dsp_tests
        "${SOURCE_DSP_SCANNED_DLL}"
        src/plugin/change_checker.cpp
        src/plugin/history.cpp
        src/plugin/parameter_types.cpp
        src/plugin/parameters.cpp
        src/plugin/processor.cpp
        src/plugin/spectrum.cpp
        src/plugin/user_presets.cpp
        test/catalog_test.cpp
        test/change_checker_test.cpp
        test/effect_test.cpp
        test/engine_test.cpp
        test/helpers.hpp
        test/history_test.cpp
        test/parameter_types_test.cpp
        test/pe_image_test.cpp
        test/processor_test.cpp
        test/room_test.cpp
        test/spectrum_test.cpp
        test/steam_test.cpp
        test/user_presets_test.cpp
        test/utility_test.cpp
        test/vmix_test.cpp
        test/vpk_test.cpp
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp"
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/hostclasses.cpp"
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/parameterchanges.cpp"
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp")
    set_source_files_properties(
        "${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/hostclasses.cpp"
        PROPERTIES COMPILE_OPTIONS -w)
    source_dsp_apply_common_config(source_dsp_tests)
    target_compile_definitions(source_dsp_tests PRIVATE SOURCE_DSP_SCANNED_DLL="${SOURCE_DSP_SCANNED_DLL}")
    target_link_libraries(source_dsp_tests PRIVATE source_dsp_effect sdk comdlg32 ole32 psapi shell32 GTest::gtest_main)
    gtest_discover_tests(source_dsp_tests)

    # An outdated layout makes controls change the wrong parameter.
    find_package(Python3 3.11 COMPONENTS Interpreter)
    if (Python3_FOUND)
        add_test(NAME EditorLayoutIsUpToDate COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/make_layout.py" --check)
    elseif (DEFINED ENV{CI})
        message(FATAL_ERROR "The test for the editor's layout needs Python 3.11 or newer.")
    else ()
        message(WARNING "Python 3.11 or newer wasn't found, so there's no test for the editor's layout.")
    endif ()
endif ()
