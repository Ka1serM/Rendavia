cmake_minimum_required(VERSION 3.29)
include(external/RmlKit/cmake/RmlKit.cmake)
project(Rendavia VERSION 0.1.0 LANGUAGES C CXX)

function(set_code_options target)
    target_compile_options(${target} PRIVATE -fno-exceptions -fno-rtti)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src")
endfunction()

add_subdirectory(external)

file(GLOB app_sources CONFIGURE_DEPENDS src/App/*.cpp src/App/Views/*.cpp)
if(NOT PLATFORM_WEB)
    file(GLOB node_sources CONFIGURE_DEPENDS src/App/Node/*.cpp)
    list(APPEND app_sources ${node_sources})
endif()
add_executable(Rendavia ${app_sources})
rmlkit_add_app(Rendavia)
set_code_options(Rendavia)
target_link_libraries(Rendavia PRIVATE monocypher)

if(PLATFORM_WEB)
    return()
endif()

file(GLOB podman_sources CONFIGURE_DEPENDS src/Shared/Podman/*.cpp)
add_library(RendaviaPodman STATIC ${podman_sources})
set_code_options(RendaviaPodman)
target_include_directories(RendaviaPodman PUBLIC "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/external/RmlKit/src")
target_link_libraries(RendaviaPodman PUBLIC reproc++ glaze::glaze)
target_link_libraries(Rendavia PRIVATE RendaviaPodman)
add_custom_command(TARGET Rendavia POST_BUILD
                   COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PROJECT_SOURCE_DIR}/RenderImage/SelfTest" "$<TARGET_FILE_DIR:Rendavia>/SelfTest")
install(DIRECTORY RenderImage/SelfTest DESTINATION .)

file(GLOB_RECURSE hub_sources CONFIGURE_DEPENDS src/Hub/*.cpp)
list(FILTER hub_sources EXCLUDE REGEX "/Hub/Main\\.cpp$")
add_library(RendaviaHubCore STATIC ${hub_sources})
set_code_options(RendaviaHubCore)
target_link_libraries(RendaviaHubCore PUBLIC RmlKit::Server RendaviaPodman sqlite libzip::zip monocypher)

rmlkit_add_server(RendaviaHub src/Hub/Main.cpp)
set_code_options(RendaviaHub)
target_link_libraries(RendaviaHub PRIVATE RendaviaHubCore)

file(GLOB_RECURSE test_sources CONFIGURE_DEPENDS Tests/*.cpp)
add_executable(RendaviaTests ${test_sources} src/App/Node/Progress.cpp src/App/Node/Workspace.cpp)
set_code_options(RendaviaTests)
target_link_libraries(RendaviaTests PRIVATE RendaviaHubCore doctest::doctest)
target_compile_definitions(RendaviaTests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS)
target_link_options(RendaviaTests PRIVATE "$<$<BOOL:${PLATFORM_LINUX}>:-static-libstdc++;-static-libgcc>")

set(RENDAVIA_NOORRAY_ZIP "" CACHE FILEPATH "The NoorRay Blender extension zip (NoorRay target NoorRay.Blender.Zip)")
cmake_path(GET RENDAVIA_NOORRAY_ZIP PARENT_PATH noorray_zip_folder)
cmake_path(GET RENDAVIA_NOORRAY_ZIP FILENAME noorray_zip_name)
add_custom_target(rendavia_image
                  COMMAND "${CMAKE_COMMAND}" -E env TMPDIR=/var/tmp
                          podman build "--build-context=noorray=${noorray_zip_folder}"
                          "--build-arg=NOORRAY_ZIP=${noorray_zip_name}"
                          -t ghcr.io/ka1serm/rendavia-render:blender-5.3.1-noorray-0.1.5 "${PROJECT_SOURCE_DIR}/RenderImage"
                  COMMENT "Building the render image"
                  VERBATIM)
