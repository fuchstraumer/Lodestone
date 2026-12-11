# Slang and SPIRV-Tools, each in its own build tree (ExternalProject). LODESTONE_ISOLATE_SLANG selects this file, and
# cmake/ConfigureSlang.cmake (add_slang_subdirectory) is the in-tree fallback.
#
# Why a separate tree:
# - No flag, cache entry, or target of this project reaches the Slang build, so a change here cannot rebuild Slang. Its
#   build step runs Ninja in its own tree, which does nothing when nothing in Slang changed.
# - Slang always builds Release with LTO, for every configuration of this project. Its API crosses the DLL boundary as
#   COM-style interfaces with no C++ library type, so a Debug lodestone can load a Release slang-compiler.dll. Before
#   this, RelWithDebInfo compiled Slang with /Ob1, and Debug compiled a Debug Slang.
# - Slang's mimalloc stays inside slang-compiler.dll, which exports none of it. In-tree, SPIRV-Tools-static linked
#   mimalloc-static (v2), and every executable that linked lodestone linked that mimalloc too. A parent project with
#   its own mimalloc then had two copies of every mi_ symbol.
#
# SPIRV-Tools builds from the same submodule (third_party/slang/external/spirv-tools), static, with no mimalloc and no
# tools, and only the SPIRV-Tools-static target. It is C++ and shares this project's CRT, so it builds in the
# configuration of this project. A parent project that already defines SPIRV-Tools-static or SPIRV-Headers keeps its
# own target.
#
# Requires: cmake/ConfigureSlang.cmake (LODESTONE_SLANG_FORWARDED_OPTIONS and copy_slang_dlls_to_target), and
# Vulkan_INCLUDE_DIR from find_package(Vulkan).

include(ExternalProject)

set(LODESTONE_ISOLATED_DIR "${CMAKE_BINARY_DIR}/_isolated")
set(LODESTONE_SLANG_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/slang")

# --- Slang ---

set(slangBinaryDir "${LODESTONE_ISOLATED_DIR}/slang-build")
set(slangOutputDir "${slangBinaryDir}/Release")
set(slangLibrary "${slangOutputDir}/lib/slang-compiler.lib")
set(slangRuntime "${slangOutputDir}/bin/slang-compiler.dll")
# The source headers, and the folder where configure_file writes slang-tag-version.h. Not Release/include:
# copy_slang_headers copies the headers there at every build with a new time, and each file that includes slang.h
# then compiled again at every build.
set(slangIncludeDirs "${LODESTONE_SLANG_SOURCE_DIR}/include" "${slangBinaryDir}/source/slang/slang-version-header")

# Slang's GitVersion.cmake runs `git describe` only when SLANG_VERSION_FULL is not defined, and it stores the result in
# the cache of the Slang tree. A Slang tree that is configured again after a submodule checkout therefore keeps the old
# tag, and the DLL then writes a new IR module version under an old tag (measured 2026-11-26: IR version 45 under
# 2026.19-87-ge9fc02c8d). The module cache folder is named by this tag. So this project reads the tag at every
# configure, passes it as a forced cache entry, and configures again when the HEAD of the submodule moves.
find_package(Git QUIET)
set(slangVersionFull "0.0.0-unknown")
set(slangVersionNumeric "0.0.0")
if (GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${LODESTONE_SLANG_SOURCE_DIR}" describe --tags --match "v20[2-9][0-9].[0-9]*"
        OUTPUT_VARIABLE slangDescribe
        RESULT_VARIABLE slangDescribeResult
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${LODESTONE_SLANG_SOURCE_DIR}" rev-parse --absolute-git-dir
        OUTPUT_VARIABLE slangGitDir
        RESULT_VARIABLE slangGitDirResult
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if (slangDescribeResult EQUAL 0 AND slangDescribe MATCHES "^v(([0-9]+(\\.[0-9]+)*).*)")
        set(slangVersionFull "${CMAKE_MATCH_1}")
        set(slangVersionNumeric "${CMAKE_MATCH_2}")
    else()
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${LODESTONE_SLANG_SOURCE_DIR}" rev-parse --short=9 HEAD
            OUTPUT_VARIABLE slangHead
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        message(WARNING "git describe finds no version tag in third_party/slang. Fetch the tags of the Slang repository. "
                        "The module cache folder name uses the commit '${slangHead}' until then.")
        set(slangVersionFull "0.0.0-${slangHead}")
    endif()
    if (slangGitDirResult EQUAL 0)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${slangGitDir}/HEAD")
    endif()
endif()

set(slangCacheArgs
    "-DSLANG_VERSION_FULL:STRING=${slangVersionFull}"
    "-DSLANG_VERSION_NUMERIC:STRING=${slangVersionNumeric}"
    "-DCMAKE_BUILD_TYPE:STRING=Release"
    "-DCMAKE_C_COMPILER:STRING=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER:STRING=${CMAKE_CXX_COMPILER}"
    "-DCMAKE_MODULE_PATH:PATH=${CMAKE_CURRENT_SOURCE_DIR}/cmake"
    "-DVulkan_INCLUDE_DIR:PATH=${Vulkan_INCLUDE_DIR}"
    "-DVulkanHeaders_INCLUDE_DIR:PATH=${Vulkan_INCLUDE_DIR}")
foreach (option IN LISTS LODESTONE_SLANG_FORWARDED_OPTIONS)
    list(APPEND slangCacheArgs "-D${option}:BOOL=${${option}}")
endforeach()

# Slang adds /W4 to its own targets, and clang-cl then prints tens of thousands of warnings about code that we do
# not own. -w disables every warning, whatever the order of the flags.
set(thirdPartyQuietArgs "")
if (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(thirdPartyQuietArgs
        "-DCMAKE_C_FLAGS:STRING=/DWIN32 /D_WINDOWS -w"
        "-DCMAKE_CXX_FLAGS:STRING=/DWIN32 /D_WINDOWS /EHsc /GR -w")
    list(APPEND slangCacheArgs ${thirdPartyQuietArgs})
endif()

ExternalProject_Add(lodestone_slang_build
    SOURCE_DIR "${LODESTONE_SLANG_SOURCE_DIR}"
    BINARY_DIR "${slangBinaryDir}"
    PREFIX "${LODESTONE_ISOLATED_DIR}/slang"
    DOWNLOAD_COMMAND ""
    UPDATE_COMMAND ""
    CMAKE_GENERATOR Ninja
    CMAKE_CACHE_ARGS ${slangCacheArgs}
    BUILD_COMMAND "${CMAKE_COMMAND}" --build "${slangBinaryDir}" --target slang
    # the stamp would skip the build after the first one. Ninja in the Slang tree decides instead
    BUILD_ALWAYS ON
    BUILD_BYPRODUCTS "${slangLibrary}" "${slangRuntime}"
    INSTALL_COMMAND ""
    USES_TERMINAL_CONFIGURE ON
    USES_TERMINAL_BUILD ON
    EXCLUDE_FROM_ALL ON)

# the version folder exists only after the first configure, and an imported target cannot name a folder that does not
# exist
file(MAKE_DIRECTORY "${slangBinaryDir}/source/slang/slang-version-header")
add_library(slang SHARED IMPORTED GLOBAL)
set_target_properties(slang PROPERTIES
    IMPORTED_LOCATION "${slangRuntime}"
    IMPORTED_IMPLIB "${slangLibrary}"
    INTERFACE_INCLUDE_DIRECTORIES "${slangIncludeDirs}")
add_dependencies(slang lodestone_slang_build)

# --- SPIRV-Headers (header only) ---

if (NOT TARGET SPIRV-Headers)
    # Dawn adds its own SPIRV-Headers target unless one exists, so this one must come first
    add_library(SPIRV-Headers INTERFACE)
    target_include_directories(SPIRV-Headers INTERFACE "${LODESTONE_SLANG_SOURCE_DIR}/external/spirv-headers/include")
endif()
if (NOT TARGET SPIRV-Headers::SPIRV-Headers)
    add_library(SPIRV-Headers::SPIRV-Headers ALIAS SPIRV-Headers)
endif()

# --- SPIRV-Tools ---

if (NOT TARGET SPIRV-Tools-static)
    set(spirvToolsSourceDir "${LODESTONE_SLANG_SOURCE_DIR}/external/spirv-tools")
    set(spirvToolsBinaryDir "${LODESTONE_ISOLATED_DIR}/spirv-tools-build")
    # one configure of the inner tree serves every configuration of this one, as Ninja Multi-Config does here
    set(spirvToolsConfigurations Debug RelWithDebInfo Release MinSizeRel)
    string(REPLACE ";" "|" spirvToolsConfigurationList "${spirvToolsConfigurations}")

    # SPIRV-Tools links into this project, so it must use the parent's C runtime. ExternalProject evaluates generator
    # expressions in a cache argument for each parent configuration, and the inner tree is configured once. So the
    # expression is escaped here, and the inner project evaluates it for each of its own configurations
    set(spirvToolsRuntimeArgs "")
    if (DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        string(REPLACE "$<" "@LODESTONE_GENEX_OPEN@" spirvToolsRuntime "${CMAKE_MSVC_RUNTIME_LIBRARY}")
        string(REPLACE ">" "$<ANGLE-R>" spirvToolsRuntime "${spirvToolsRuntime}")
        string(REPLACE "@LODESTONE_GENEX_OPEN@" "$<1:$><" spirvToolsRuntime "${spirvToolsRuntime}")
        set(spirvToolsRuntimeArgs
            "-DCMAKE_MSVC_RUNTIME_LIBRARY:STRING=${spirvToolsRuntime}"
            "-DCMAKE_POLICY_DEFAULT_CMP0091:STRING=NEW")
    endif()

    set(spirvToolsByproducts "")
    foreach (configuration IN LISTS spirvToolsConfigurations)
        list(APPEND spirvToolsByproducts "${spirvToolsBinaryDir}/source/${configuration}/SPIRV-Tools.lib")
    endforeach()

    ExternalProject_Add(lodestone_spirv_tools_build
        SOURCE_DIR "${spirvToolsSourceDir}"
        BINARY_DIR "${spirvToolsBinaryDir}"
        PREFIX "${LODESTONE_ISOLATED_DIR}/spirv-tools"
        DOWNLOAD_COMMAND ""
        UPDATE_COMMAND ""
        LIST_SEPARATOR |
        CMAKE_GENERATOR "Ninja Multi-Config"
        CMAKE_CACHE_ARGS
            "-DCMAKE_CONFIGURATION_TYPES:STRING=${spirvToolsConfigurationList}"
            "-DCMAKE_C_COMPILER:STRING=${CMAKE_C_COMPILER}"
            "-DCMAKE_CXX_COMPILER:STRING=${CMAKE_CXX_COMPILER}"
            "-DSPIRV-Headers_SOURCE_DIR:PATH=${LODESTONE_SLANG_SOURCE_DIR}/external/spirv-headers"
            "-DSPIRV_SKIP_TESTS:BOOL=ON"
            "-DSPIRV_SKIP_EXECUTABLES:BOOL=ON"
            "-DSPIRV_WERROR:BOOL=OFF"
            "-DSPIRV_TOOLS_BUILD_STATIC:BOOL=ON"
            "-DSPIRV_TOOLS_USE_MIMALLOC:BOOL=OFF"
            "-DSKIP_SPIRV_TOOLS_INSTALL:BOOL=ON"
            ${spirvToolsRuntimeArgs}
            ${thirdPartyQuietArgs}
        # a parent configuration that the inner tree does not know (for example Profile) builds the Release library;
        # the parent maps it to Release with CMAKE_MAP_IMPORTED_CONFIG_<CONFIG>
        BUILD_COMMAND "${CMAKE_COMMAND}" --build "${spirvToolsBinaryDir}"
            --config $<IF:$<CONFIG:Debug,RelWithDebInfo,Release,MinSizeRel>,$<CONFIG>,Release>
            --target SPIRV-Tools-static
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS ${spirvToolsByproducts}
        INSTALL_COMMAND ""
        EXCLUDE_FROM_ALL ON)

    add_library(SPIRV-Tools-static STATIC IMPORTED GLOBAL)
    foreach (configuration IN LISTS spirvToolsConfigurations)
        string(TOUPPER "${configuration}" configurationUpper)
        set_target_properties(SPIRV-Tools-static PROPERTIES
            "IMPORTED_LOCATION_${configurationUpper}" "${spirvToolsBinaryDir}/source/${configuration}/SPIRV-Tools.lib")
    endforeach()
    set_target_properties(SPIRV-Tools-static PROPERTIES
        IMPORTED_CONFIGURATIONS "${spirvToolsConfigurations}"
        INTERFACE_INCLUDE_DIRECTORIES "${spirvToolsSourceDir}/include")
    add_dependencies(SPIRV-Tools-static lodestone_spirv_tools_build)
endif()
