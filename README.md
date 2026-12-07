# Lemon
_Multithreaded rendering engine framework_

## Platform Specifications

* GLFW windowing library

* GLEW context and extension management (OpenGL backend)

* Vulkan/MoltenVK rendering backend (Apple platforms)

The library will also aim to utilize modern graphical API features with no emphasis on backwards-compatibility for old OpenGL versions or features.

* OpenGL 4.6 (core profiles; no immediate mode support)

* Vulkan 1.0+ via MoltenVK on Apple platforms, which ship no OpenGL newer than 4.1

Through inheritance of GLFW's and Kronos' APIs' wide platform support, the library should also implicitly support several platforms and architectures.

- [x] Windows
- [x] Linux
- [x] macOS
- [x] X86
- [x] ARM32/64

## Building

The GLFW and GLEW dependencies are vendored with the repository; the system OpenGL library must be installed for OpenGL builds.  On Apple platforms, a LunarG Vulkan SDK (which bundles the MoltenVK ICD loader) must be installed; the build discovers it through the `VULKAN_SDK` environment variable, the `LEMON_VULKAN_SDK` CMake cache variable, or the newest directory in `~/VulkanSDK`.

```
mkdir build && cd build
cmake .. && make -j
./LemonRuntime
```

Setting `LEMON_VK_VALIDATE=1` when running the Apple (Vulkan) build enables the Vulkan validation layer and debug messenger.

## Rendering Backends

`LemonRuntime` selects its backend at compile time: OpenGL (GLEW) on Windows and Linux, and Vulkan through MoltenVK on macOS.  Shader sources in `shaders/` are shared GLSL between both backends, compiled at runtime by GLEW or by shaderc into SPIR-V (under `-DLEMON_VULKAN`).
