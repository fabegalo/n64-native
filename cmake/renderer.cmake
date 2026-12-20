# Standalone subset from the pinned parallel-rdp/config.mk. No Granite WSI, validation
# renderer, emulator frontend or shader compiler linked into the diagnostic.
set(gpu "${PROJECT_SOURCE_DIR}/.local/aot/gpu")
if((MSVC OR CMAKE_SYSTEM_NAME STREQUAL "Linux") AND EXISTS "${gpu}/shaders/slangmosh.hpp")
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
  target_compile_definitions(n64-rdp PRIVATE GRANITE_VULKAN_SPIRV_CROSS)
  if(MSVC)
    target_compile_definitions(n64-rdp PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX)
    target_compile_options(n64-rdp PRIVATE /bigobj /Zc:preprocessor)
    target_link_libraries(n64-rdp PRIVATE winmm)
  else()
    find_package(Threads REQUIRED)
    target_link_libraries(n64-rdp PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
  endif()
endif()
