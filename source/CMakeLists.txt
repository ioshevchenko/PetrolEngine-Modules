# C# Source module package (managed/content-only dynamic module, no native DLL).
# Requires PETROL_DOTNET and PETROL_SOURCE_API_DLL from the parent CMakeLists.txt.
if(NOT PETROL_DOTNET)
    find_program(PETROL_DOTNET dotnet)
endif()
if(NOT PETROL_DOTNET)
    message(FATAL_ERROR "The source/ module requires the .NET SDK (dotnet)")
endif()
if(NOT PETROL_SOURCE_API_DLL OR NOT EXISTS "${PETROL_SOURCE_API_DLL}")
    message(FATAL_ERROR "The source/ module requires PETROL_SOURCE_API_DLL pointing at Petrol.Api.dll")
endif()

set(PETROL_SOURCE_MOUNT_PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/Petrol.SourceMount/Petrol.SourceMount.csproj")
set(PETROL_SOURCE_VIEWER_PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/Petrol.SourceViewer/Petrol.SourceViewer.csproj")
set(PETROL_SOURCE_TESTS_PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/Petrol.SourceMount.Tests/Petrol.SourceMount.Tests.csproj")
set(PETROL_SOURCE_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/stage/modules/source")
if(DEFINED PETROL_CSHARP_TARGET_FRAMEWORK AND NOT "${PETROL_CSHARP_TARGET_FRAMEWORK}" STREQUAL "")
    set(_petrol_source_tfm "${PETROL_CSHARP_TARGET_FRAMEWORK}")
else()
    set(_petrol_source_tfm "net10.0")
endif()

add_custom_target(PetrolSourceMount
    COMMAND "${PETROL_DOTNET}" build "${PETROL_SOURCE_MOUNT_PROJECT}" -c Release
        "-p:PetrolTargetFramework=${_petrol_source_tfm}"
        "-p:PetrolApiPath=${PETROL_SOURCE_API_DLL}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Building C# Source game mount (${_petrol_source_tfm})"
    VERBATIM)

add_custom_target(PetrolSourceViewer
    COMMAND "${PETROL_DOTNET}" build "${PETROL_SOURCE_VIEWER_PROJECT}" -c Release
        "-p:PetrolTargetFramework=${_petrol_source_tfm}"
        "-p:PetrolApiPath=${PETROL_SOURCE_API_DLL}"
        "-p:SourceModuleStageDir=${PETROL_SOURCE_STAGE_DIR}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    DEPENDS PetrolSourceMount
    COMMENT "Building C# Source viewer and staging modules/source/ (${_petrol_source_tfm})"
    VERBATIM)

# Copy the single self-contained package into the repository's modules staging tree.
add_custom_target(PetrolSourceStage
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/mounts"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/modes"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/shaders"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${PETROL_SOURCE_STAGE_DIR}/source.module.json"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/source.module.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${PETROL_SOURCE_STAGE_DIR}/mounts/Petrol.SourceMount.dll"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/mounts/Petrol.SourceMount.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${PETROL_SOURCE_STAGE_DIR}/modes/source_viewer.json"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/modes/source_viewer.json"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${PETROL_SOURCE_STAGE_DIR}/modes/Petrol.SourceViewer.dll"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/modes/Petrol.SourceViewer.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        "${PETROL_MODULES_OUTPUT_DIR}/modules/source/shaders"
    DEPENDS PetrolSourceViewer
    COMMENT "Staging C# Source module package (including shaders/)"
    VERBATIM)

add_custom_target(PetrolSourceMountBuild ALL DEPENDS PetrolSourceStage)

if(PETROL_MODULES_BUILD_TESTS)
    add_custom_target(PetrolSourceMountTests
        COMMAND "${PETROL_DOTNET}" test "${PETROL_SOURCE_TESTS_PROJECT}" -c Release
            "-p:PetrolTargetFramework=${_petrol_source_tfm}"
            "-p:PetrolApiPath=${PETROL_SOURCE_API_DLL}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "Running C# Source mount tests (${_petrol_source_tfm})"
        VERBATIM)
    add_test(NAME source_mount
        COMMAND "${PETROL_DOTNET}" test "${PETROL_SOURCE_TESTS_PROJECT}" -c Release
            "-p:PetrolTargetFramework=${_petrol_source_tfm}"
            "-p:PetrolApiPath=${PETROL_SOURCE_API_DLL}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
