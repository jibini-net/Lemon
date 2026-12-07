cmake_minimum_required (VERSION 3.10)

project ("Lemon")

#
# Export to root and library directories upon build
#
set (CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
set (CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set (CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

set (CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR})
set (CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

#
# Register Lemon core and extension libraries
#
add_library (LemonCore STATIC
    "core/bootstrap.h"
    "core/logger.h"
    "core/logger.cpp"
    "core/deque.h"

    "core/worker_thread.h"
    "core/worker_thread.cpp"
    "core/resource.h"
    "core/resource.cpp"
    "core/application.h"
    "core/application.cpp"
    "core/context.h"
    "core/context.cpp"
    "core/mat_vec.h"
    "core/mat_vec.cpp"

    "core/shader_buffer.h"
    "core/shader_program.h"
    "core/static_mesh.h"
    )
# Copy resource files to build output directory
add_custom_target (ShaderResources ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/shaders
    ${CMAKE_BINARY_DIR}/shaders
)
add_dependencies (LemonCore ShaderResources)

add_custom_target (ModelResources ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/models
    ${CMAKE_BINARY_DIR}/models
)
add_dependencies (LemonCore ModelResources)

# Linux build requires linking of thread libraries
if (UNIX)
    set (THREADS_PREFER_PTHREAD_FLAG ON)
    find_package (Threads REQUIRED)
    target_link_libraries (LemonCore PRIVATE Threads::Threads)
endif (UNIX)

# Disable warnings on windows related to logger
if (MSVC)
    add_definitions (-D_CRT_SECURE_NO_WARNINGS)
endif (MSVC)

# Extension implementation for GLFW
add_library (LemonExt_GLFW STATIC
    "ext_glfw/ext_glfw.h"
    "ext_glfw/ext_glfw.cpp"
    )
# GLFW extension requires core library
target_link_libraries (LemonExt_GLFW LemonCore)

# Extension implementation for OpenGL
add_library (LemonExt_OpenGL STATIC
    "ext_opengl/ext_opengl.h"
    "ext_opengl/ext_opengl.cpp"
    
    "ext_opengl/gl_context.h"
    "ext_opengl/gl_context.cpp"
    "ext_opengl/gl_ssbo.h"
    "ext_opengl/gl_ssbo.cpp"
    "ext_opengl/gl_program.h"
    "ext_opengl/gl_program.cpp"
    )
# OpenGL extension requires core library
target_link_libraries (LemonExt_OpenGL LemonCore)
# OpenGL extension requires GLFW
target_link_libraries (LemonExt_OpenGL LemonExt_GLFW)

#
# Lemon core executable for context bootstrap
#
add_executable (LemonRuntime
    "core/bootstrap.cpp"
    )
# Lemon runtime requires core library
target_link_libraries (LemonRuntime LemonCore)
# Lemon runtime requires the binding libraries
target_link_libraries (LemonRuntime LemonExt_OpenGL)

#
# System OpenGL library (must be installed)
#
if (UNIX)
    set (OpenGL_GL_PREFERENCE "GLVND")
endif (UNIX)
find_package (OpenGL REQUIRED)
target_link_libraries (LemonExt_OpenGL OpenGL::GL)

#
# Vulkan SDK (must be installed; on macOS the loader dispatches to MoltenVK)
#
# macOS ships no OpenGL newer than 4.1, and this engine's SSBO pipeline
# requires 4.3+, so Apple builds render through Vulkan/MoltenVK instead
#
if (APPLE)
    set (LEMON_VULKAN_SDK "" CACHE PATH "Root of the installed Vulkan SDK")
    if (NOT LEMON_VULKAN_SDK AND DEFINED ENV{VULKAN_SDK})
        set (LEMON_VULKAN_SDK "$ENV{VULKAN_SDK}")
    endif ()
    if (NOT LEMON_VULKAN_SDK)
        file (GLOB sdk_candidates "$ENV{HOME}/VulkanSDK/*")
        if (sdk_candidates)
            if (CMAKE_VERSION VERSION_GREATER_EQUAL 3.18)
                # Natural order keeps 1.10.x newer than 1.9.x
                list (SORT sdk_candidates COMPARE NATURAL)
            else ()
                list (SORT sdk_candidates)
            endif ()
            list (GET sdk_candidates -1 LEMON_VULKAN_SDK)
        endif ()
    endif ()
    # Newer SDK releases nest the platform root one level deeper
    if (LEMON_VULKAN_SDK AND NOT IS_DIRECTORY "${LEMON_VULKAN_SDK}/lib"
        AND IS_DIRECTORY "${LEMON_VULKAN_SDK}/macOS/lib")
        set (LEMON_VULKAN_SDK "${LEMON_VULKAN_SDK}/macOS")
    endif ()
    if (NOT LEMON_VULKAN_SDK OR NOT IS_DIRECTORY "${LEMON_VULKAN_SDK}/lib")
        message (FATAL_ERROR "Vulkan SDK not found; set LEMON_VULKAN_SDK or "
            "install the SDK into ~/VulkanSDK")
    endif ()

    # Extension implementation for Vulkan
    add_library (LemonExt_Vulkan STATIC
        "ext_vulkan/ext_vulkan.h"
        "ext_vulkan/ext_vulkan.cpp"
        "ext_vulkan/vk_util.h"

        "ext_vulkan/vk_context.h"
        "ext_vulkan/vk_context.cpp"
        "ext_vulkan/vk_ssbo.h"
        "ext_vulkan/vk_ssbo.cpp"
        "ext_vulkan/vk_program.h"
        "ext_vulkan/vk_program.cpp"
        )
    # Vulkan extension requires core library and GLFW windowing
    target_link_libraries (LemonExt_Vulkan LemonCore LemonExt_GLFW)
    target_include_directories (LemonExt_Vulkan PUBLIC "${LEMON_VULKAN_SDK}/include")
    target_link_libraries (LemonExt_Vulkan
        "${LEMON_VULKAN_SDK}/lib/libvulkan.dylib"
        "${LEMON_VULKAN_SDK}/lib/libshaderc_shared.dylib"
        )
    # Tells the loader where the MoltenVK ICD manifest lives unless the
    # environment already points it there (see vk_context.cpp)
    target_compile_definitions (LemonExt_Vulkan PUBLIC
        LEMON_MOLTENVK_ICD_JSON="${LEMON_VULKAN_SDK}/share/vulkan/icd.d/MoltenVK_icd.json")

    # The runtime renders through Vulkan on macOS
    target_link_libraries (LemonRuntime LemonExt_Vulkan)
    target_compile_definitions (LemonRuntime PRIVATE LEMON_USE_VULKAN)

    # GLFW locates the Vulkan loader with dlopen("libvulkan.1.dylib"), which
    # searches this executable's rpaths at runtime
    set_target_properties (LemonRuntime PROPERTIES
        BUILD_RPATH "${LEMON_VULKAN_SDK}/lib")
endif (APPLE)

#
# GLFW v3.5.1 (extract into project directory)
#
set (GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set (GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set (GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory ("glfw")
target_link_libraries (LemonExt_GLFW glfw ${GLFW_LIBRARIES})

#
# GLEW v2.3.1 (extract into project directory)
#
add_subdirectory ("glew/build/cmake")
target_link_libraries (LemonExt_OpenGL glew_s ${GLEW_LIBRARIES})

#
# Include source roots from project and GLFW/GLEW
#
include_directories (${PROJECT_SOURCE_DIR})
include_directories (${PROJECT_SOURCE_DIR}/glfw/include)
include_directories (${PROJECT_SOURCE_DIR}/glew/include)