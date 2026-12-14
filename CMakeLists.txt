cmake_minimum_required(VERSION 3.25)
project(n64_native LANGUAGES CXX)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/compute_version.py"
  OUTPUT_VARIABLE N64_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "n64-native ${N64_VERSION}")
file(WRITE "${CMAKE_BINARY_DIR}/toolchain.txt"
  "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\n${CMAKE_VERSION}\n${CMAKE_BUILD_TYPE}\n${N64_VERSION}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/scripts/compute_version.py" "${PROJECT_SOURCE_DIR}/.git/HEAD")
if(EXISTS "${PROJECT_SOURCE_DIR}/.git/refs/heads/main")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/.git/refs/heads/main")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options(/W4 /permissive- /utf-8)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(content STATIC src/content/cartridge.cpp src/content/sha256.cpp src/content/catalog.cpp)
target_include_directories(content PUBLIC include)
add_executable(n64-native src/cli/main.cpp)
target_link_libraries(n64-native PRIVATE content)
target_compile_definitions(n64-native PRIVATE N64_VERSION="${N64_VERSION}")
install(TARGETS n64-native RUNTIME DESTINATION .)
install(FILES LICENSE THIRD_PARTY_NOTICES.md deps.lock.json DESTINATION .)

enable_testing()
add_test(NAME content.cli COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/content.py"
  "$<TARGET_FILE:n64-native>" "${N64_VERSION}")
add_test(NAME version.rules COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/version.py")
add_test(NAME distribution.gates COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/distribution.py")
add_test(NAME aot.discovery COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/analysis.py")
set_tests_properties(content.cli version.rules distribution.gates aot.discovery PROPERTIES TIMEOUT 60)

set(aot "${PROJECT_SOURCE_DIR}/.local/aot")
if(EXISTS "${aot}/src/include/recomp.h")
  add_executable(n64-variant-test EXCLUDE_FROM_ALL tests/runtime_variants.cpp src/runtime/machine.cpp)
  target_include_directories(n64-variant-test PRIVATE src/runtime src/content "${aot}/src/include")
  target_link_libraries(n64-variant-test PRIVATE content)
endif()
find_package(SDL3 3.4.22 CONFIG QUIET PATHS "${aot}/build/sdl" NO_DEFAULT_PATH)
if(SDL3_FOUND)
  add_executable(n64-session-test EXCLUDE_FROM_ALL tests/sdl_session.cpp)
  target_include_directories(n64-session-test PRIVATE src/runtime)
  target_link_libraries(n64-session-test PRIVATE SDL3::SDL3-static)
endif()

# Opt-in driver check. Building the catalog CLI never requires a Vulkan SDK.
find_package(Vulkan QUIET)
if(Vulkan_FOUND)
  add_executable(n64-vulkan-memory EXCLUDE_FROM_ALL tests/vulkan_memory.cpp)
  target_include_directories(n64-vulkan-memory PRIVATE src/runtime)
  target_link_libraries(n64-vulkan-memory PRIVATE Vulkan::Vulkan)
endif()

# Standalone subset from the pinned parallel-rdp/config.mk. No Granite WSI, validation
# renderer, emulator frontend or shader compiler linked into the diagnostic.
set(gpu "${PROJECT_SOURCE_DIR}/.local/aot/gpu")
if(MSVC AND EXISTS "${gpu}/shaders/slangmosh.hpp")
  set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
  enable_language(C)
  set(rdp "${gpu}/parallel-rdp/parallel-rdp")
  set(granite "${gpu}/Granite")
  set(cross "${gpu}/SPIRV-Cross")
  set(vulkan buffer buffer_pool command_buffer command_pool context cookie descriptor_set
    device event_manager fence fence_manager image indirect_layout memory_allocator pipeline_event
    query_pool render_pass sampler semaphore semaphore_manager shader texture/texture_format)
  list(TRANSFORM vulkan PREPEND "${granite}/vulkan/")
  list(TRANSFORM vulkan APPEND ".cpp")
  set(util arena_allocator logging thread_id aligned_alloc timer timeline_trace_file environment thread_name)
  list(TRANSFORM util PREPEND "${granite}/util/")
  list(TRANSFORM util APPEND ".cpp")
  add_library(n64-rdp STATIC EXCLUDE_FROM_ALL src/runtime/original_gpu.cpp
    ${rdp}/command_ring.cpp ${rdp}/rdp_device.cpp ${rdp}/rdp_dump_write.cpp
    ${rdp}/rdp_renderer.cpp ${rdp}/video_interface.cpp ${vulkan} ${util} ${gpu}/volk/volk.c
    ${cross}/spirv_cfg.cpp ${cross}/spirv_cross.cpp ${cross}/spirv_cross_parsed_ir.cpp ${cross}/spirv_parser.cpp)
  target_include_directories(n64-rdp PRIVATE ${gpu} ${rdp} ${gpu}/volk ${granite}/vulkan
    ${gpu}/Vulkan-Headers/include ${granite}/util ${cross})
  target_compile_definitions(n64-rdp PRIVATE GRANITE_VULKAN_SPIRV_CROSS VK_USE_PLATFORM_WIN32_KHR NOMINMAX)
  target_compile_options(n64-rdp PRIVATE /bigobj /Zc:preprocessor)
  add_executable(n64-rdp-test EXCLUDE_FROM_ALL tests/original_gpu.cpp)
  target_include_directories(n64-rdp-test PRIVATE src/runtime)
  target_link_libraries(n64-rdp-test PRIVATE n64-rdp winmm)
  if(TARGET n64-session-test)
    target_compile_definitions(n64-session-test PRIVATE N64_ORIGINAL_GPU)
    target_link_libraries(n64-session-test PRIVATE n64-rdp winmm)
  endif()
endif()
