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
set(RENDAVIA_SERVER_URL "wss://rendavia.marcelk.dev/rpc" CACHE STRING "The WebSocket of the server that the desktop app connects to")
add_executable(Rendavia ${app_sources})
rmlkit_add_app(Rendavia SCHEME light)
set_code_options(Rendavia)
target_link_libraries(Rendavia PRIVATE monocypher)
target_compile_definitions(Rendavia PRIVATE RENDAVIA_SERVER_URL="${RENDAVIA_SERVER_URL}")

if(PLATFORM_WEB)
    return()
endif()

file(GLOB podman_sources CONFIGURE_DEPENDS src/Shared/Podman/*.cpp)
add_library(RendaviaPodman STATIC ${podman_sources})
set_code_options(RendaviaPodman)
target_include_directories(RendaviaPodman PUBLIC "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/external/RmlKit/src")
target_link_libraries(RendaviaPodman PUBLIC reproc++ glaze::glaze)
target_link_libraries(Rendavia PRIVATE RendaviaPodman)

file(GLOB_RECURSE hub_sources CONFIGURE_DEPENDS src/Hub/*.cpp)
list(FILTER hub_sources EXCLUDE REGEX "/Hub/Main\\.cpp$")
add_library(RendaviaHubCore STATIC ${hub_sources})
set_code_options(RendaviaHubCore)
target_link_libraries(RendaviaHubCore PUBLIC RmlKit::Server glaze::glaze sqlite libzip::zip monocypher)

rmlkit_add_server(RendaviaServer src/Hub/Main.cpp)
set_target_properties(RendaviaServer PROPERTIES OUTPUT_NAME rendavia-server)
set_code_options(RendaviaServer)
target_link_libraries(RendaviaServer PRIVATE RendaviaHubCore)

file(GLOB_RECURSE test_sources CONFIGURE_DEPENDS Tests/*.cpp)
add_executable(RendaviaTests ${test_sources} src/App/Node/Progress.cpp src/App/Node/Workspace.cpp src/App/Views/LinkedFiles.cpp)
set_code_options(RendaviaTests)
target_link_libraries(RendaviaTests PRIVATE RendaviaHubCore RendaviaPodman doctest::doctest)
target_compile_definitions(RendaviaTests PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS)
target_link_options(RendaviaTests PRIVATE "$<$<BOOL:${PLATFORM_LINUX}>:-static-libstdc++;-static-libgcc>")

set(RENDAVIA_NOORRAY_ZIP "" CACHE FILEPATH "The NoorRay Blender extension zip (NoorRay target NoorRay.Blender.Zip)")
cmake_path(GET RENDAVIA_NOORRAY_ZIP FILENAME noorray_zip_name)
set(image_downloads "${CMAKE_BINARY_DIR}/image-downloads")
set(blender_tar "${image_downloads}/blender-5.3.1-linux-x64.tar.xz")
add_custom_target(rendavia_image
                  COMMAND "${CMAKE_COMMAND}" -E make_directory "${image_downloads}"
                  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${RENDAVIA_NOORRAY_ZIP}" "${image_downloads}"
                  COMMAND sh -c "test -f \"$1\" || curl -fsSLo \"$1\" https://download.blender.org/release/Blender5.3/blender-5.3.1-linux-x64.tar.xz" sh
                          "${blender_tar}"
                  COMMAND "${CMAKE_COMMAND}" -E env TMPDIR=/var/tmp
                          podman build "--build-context=downloads=${image_downloads}"
                          "--build-arg=NOORRAY_ZIP=${noorray_zip_name}"
                          -t ghcr.io/ka1serm/rendavia-render:blender-5.3.1-noorray-0.1.6 "${PROJECT_SOURCE_DIR}/RenderImage"
                  COMMENT "Building the render image"
                  VERBATIM)
