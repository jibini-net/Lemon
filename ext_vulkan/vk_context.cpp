#include "vk_context.h"

#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <thread>

namespace lemon
{
    vk_context::vk_context() : context()
    {
        log.info("Creating a new Vulkan context and pipelines");

        // The Vulkan loader only discovers MoltenVK (the Vulkan driver on
        // macOS) through an ICD manifest; set the pointer before any loader
        // call unless the environment already provides one
        #ifdef LEMON_MOLTENVK_ICD_JSON
        if (!std::getenv("VK_DRIVER_FILES") && !std::getenv("VK_ICD_FILENAMES"))
            setenv("VK_DRIVER_FILES", LEMON_MOLTENVK_ICD_JSON, 1);
        #endif

        // Initialize the Vulkan instance on the context's dedicated thread
        this->perform([&]()
        {
            this->_create_instance();
        }, true);

        // GLFW window must be created on main thread
        application::main_thread.execute_wait([&]()
        {
            glfwDefaultWindowHints();
            // Vulkan takes over all drawing on the surface
            glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);

            this->window_handle = glfwCreateWindow(1400, 900, "Lemon", NULL, NULL);
            if (!this->window_handle)
                throw std::runtime_error("Could not create the GLFW window for Vulkan");

            vk_check(glfwCreateWindowSurface(this->instance, this->window_handle,
                NULL, &this->surface), "glfwCreateWindowSurface");

            // The window's close request is observed on the main thread by
            // the GLFW poll loop, immediately after the pump which updates
            // it; this context's thread never queries GLFW window state
            this->close_poll_key = glfw_context::add_close_poll([this]()
            {
                if (glfwWindowShouldClose(this->window_handle))
                    this->should_close.store(true);
            });
        });

        // Build the device, swapchain, and frame state on the context thread
        this->perform([&]()
        {
            this->_select_physical_device();
            this->_create_logical_device();
            this->_create_swapchain();
            this->_create_depth_buffer();
            this->_create_render_pass();
            this->_create_framebuffers();
            this->_create_frames();
            this->_create_layouts();

            this->clear_values[0].color =
                {{ 0.1f, 0.06f, 0.0f, 1.0f }};
            this->clear_values[1].depthStencil = { 1.0f, 0 };

            // Open the first frame so drawing can begin immediately
            this->_begin_frame();
        }, true);
    }

    vk_context::~vk_context()
    {
        log.info("Destroying Vulkan context and related resources");

        // All device-scoped objects must be destroyed while the device is
        // alive, on the context thread which recorded against it
        try
        {
            this->perform([&]()
            {
                // Drain the GPU before releasing anything it may read
                vkDeviceWaitIdle(this->device);

                // An open frame's recording references resources already
                // destroyed by resource destructors; end it without submit.
                // Wrapped: it is the only call in this sequence which can
                // throw, and an abort failure must not skip the destroys
                // below (leaving the device and every object on it live)
                try
                {
                    this->abort_open_frame();
                } catch(const std::exception& ex)
                {
                    auto error = ex.what();
                    this->log.warn("Could not discard the in-progress frame "
                        "during teardown: " + std::string(error));
                }

                for (uint32_t i = 0; i < frame_slots; i++)
                {
                    if (this->fences[i] != VK_NULL_HANDLE)
                        vkDestroyFence(this->device, this->fences[i], NULL);
                    if (this->acquire_fences[i] != VK_NULL_HANDLE)
                        vkDestroyFence(this->device, this->acquire_fences[i], NULL);
                }

                if (this->command_pool != VK_NULL_HANDLE)
                {
                    vkDestroyCommandPool(this->device, this->command_pool, NULL);
                    this->command_pool = VK_NULL_HANDLE;
                }

                this->_destroy_swapchain_objects();

                for (auto view : this->swapchain_views)
                    vkDestroyImageView(this->device, view, NULL);
                this->swapchain_views.clear();

                if (this->swapchain != VK_NULL_HANDLE)
                {
                    vkDestroySwapchainKHR(this->device, this->swapchain, NULL);
                    this->swapchain = VK_NULL_HANDLE;
                }

                if (this->depth_view != VK_NULL_HANDLE)
                    vkDestroyImageView(this->device, this->depth_view, NULL);
                if (this->depth_image != VK_NULL_HANDLE)
                    vkDestroyImage(this->device, this->depth_image, NULL);
                if (this->depth_memory != VK_NULL_HANDLE)
                    vkFreeMemory(this->device, this->depth_memory, NULL);

                if (this->render_pass != VK_NULL_HANDLE)
                {
                    vkDestroyRenderPass(this->device, this->render_pass, NULL);
                    this->render_pass = VK_NULL_HANDLE;
                }

                if (this->descriptor_pool != VK_NULL_HANDLE)
                {
                    vkDestroyDescriptorPool(this->device, this->descriptor_pool, NULL);
                    this->descriptor_pool = VK_NULL_HANDLE;
                }

                for (auto layout : this->set_layouts)
                    if (layout != VK_NULL_HANDLE)
                        vkDestroyDescriptorSetLayout(this->device, layout, NULL);

                if (this->pipeline_layout != VK_NULL_HANDLE)
                    vkDestroyPipelineLayout(this->device, this->pipeline_layout, NULL);

                vkDestroyDevice(this->device, NULL);
                this->device = VK_NULL_HANDLE;
            }, true);
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not destroy Vulkan device resources: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while destroying Vulkan device resources");
        }

        // GLFW windows must be destroyed on the main thread
        auto window_handle = this->window_handle;

        // Wrapped because a teardown which races the main thread's release is
        // refused with worker_closed, and this destructor is implicitly
        // noexcept: an exception escaping here would call std::terminate
        // instead of finishing the shutdown
        try
        {
            application::main_thread.execute_wait([=, this]()
            {
                // Stop polling the window's state in the same main-thread
                // task which destroys the handle: no poll can query the
                // window after this point
                glfw_context::remove_close_poll(this->close_poll_key);
                glfwDestroyWindow(window_handle);
            });
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not destroy the GLFW window on the main thread: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while destroying the GLFW window on the main thread");
        }

        // Instance-scoped objects are thread-free and outlive the device
        if (this->debug_messenger != VK_NULL_HANDLE)
        {
            auto destroy_messenger = (PFN_vkDestroyDebugUtilsMessengerEXT)
                vkGetInstanceProcAddr(this->instance, "vkDestroyDebugUtilsMessengerEXT");
            if (destroy_messenger)
                destroy_messenger(this->instance, this->debug_messenger, NULL);
        }
        if (this->surface != VK_NULL_HANDLE)
            vkDestroySurfaceKHR(this->instance, this->surface, NULL);
        if (this->instance != VK_NULL_HANDLE)
            vkDestroyInstance(this->instance, NULL);
    }

    void vk_context::update()
    {
        this->perform([&]()
        {
            this->_end_and_present_frame();

            // The window's close request is raised on the main thread by
            // the GLFW poll loop, which queries the window immediately
            // after its event pump (see the constructor): GLFW window state
            // may only be touched on the main thread, and reading it here
            // would race the pump's writes.  The flag only ever rises, so
            // this check can never clobber a concurrent kill()
            if (this->should_close.load())
                return;

            this->_begin_frame();
        }, true);
    }

    bool vk_context::is_alive()
    {
        return !this->should_close.load();
    }

    void vk_context::kill()
    {
        this->should_close.store(true);
    }

    void vk_context::draw(unsigned int vertex_count)
    {
        // Captured by value: perform is asynchronous, so a reference to the
        // parameter would dangle before the task runs on the context thread
        this->perform([this, vertex_count]()
        {
            auto command_buffer = this->get_command_buffer();
            if (command_buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to draw with no Vulkan frame open");
                return;
            }

            // Vertex pulling: the shader reads positions from the bound
            // mesh buffer, so there is no vertex buffer or index buffer
            vkCmdDraw(command_buffer, vertex_count, 1, 0, 0);
        });
    }

    uint32_t vk_context::find_host_visible_memory_type(uint32_t type_bits) const
    {
        // Prefer device-local host-visible memory (fast on Apple Silicon,
        // where MoltenVK maps it to shared Metal storage)
        uint32_t index = this->_find_memory_type(type_bits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
            | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        if (index == UINT32_MAX)
            index = this->_find_memory_type(type_bits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

        if (index == UINT32_MAX)
            throw std::runtime_error("No host-visible device memory type is available");

        return index;
    }

    VkDescriptorSet vk_context::allocate_descriptor_set(unsigned int set_index,
        VkBuffer buffer, VkDeviceSize size)
    {
        VkDescriptorSetAllocateInfo alloc_info {};
        alloc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc_info.descriptorPool = this->descriptor_pool;
        alloc_info.descriptorSetCount = 1;
        alloc_info.pSetLayouts = &this->set_layouts[set_index];

        VkDescriptorSet set;
        vk_check(vkAllocateDescriptorSets(this->device, &alloc_info, &set),
            "vkAllocateDescriptorSets");

        VkDescriptorBufferInfo buffer_info {};
        buffer_info.buffer = buffer;
        buffer_info.offset = 0;
        buffer_info.range = size;

        VkWriteDescriptorSet write {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 0;
        write.dstArrayElement = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.descriptorCount = 1;
        write.pBufferInfo = &buffer_info;

        vkUpdateDescriptorSets(this->device, 1, &write, 0, NULL);
        return set;
    }

    // ---------------------------------------------------------------------
    // Internal construction steps (all run on the context thread)
    // ---------------------------------------------------------------------

    void vk_context::_create_instance()
    {
        uint32_t extension_count = 0;
        const char** glfw_extensions = glfwGetRequiredInstanceExtensions(&extension_count);
        if (!glfw_extensions)
            throw std::runtime_error("GLFW could not report Vulkan instance extensions; "
                "is a Vulkan loader or MoltenVK installed?");

        std::vector<const char*> extensions(glfw_extensions, glfw_extensions + extension_count);

        // MoltenVK registers itself as a portability driver; the loader only
        // exposes such drivers to instances which request them explicitly,
        // otherwise vkCreateInstance reports an incompatible driver
        uint32_t available_count = 0;
        vkEnumerateInstanceExtensionProperties(NULL, &available_count, NULL);
        std::vector<VkExtensionProperties> available(available_count);
        vkEnumerateInstanceExtensionProperties(NULL, &available_count, available.data());

        bool portability_supported = false;
        for (auto& property : available)
            if (strcmp(property.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
                portability_supported = true;

        if (portability_supported)
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

        // MoltenVK's VK_KHR_portability_subset device extension depends on
        // this instance extension when the instance targets Vulkan 1.0
        for (auto& property : available)
            if (strcmp(property.extensionName,
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0)
            {
                extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
                break;
            }

        // The Khronos validation layer catches buffer, descriptor, and barrier
        // mistakes; enabled only when requested so normal runs stay fast
        std::vector<const char*> layers;
        if (std::getenv("LEMON_VK_VALIDATE"))
        {
            uint32_t layer_count = 0;
            vkEnumerateInstanceLayerProperties(&layer_count, NULL);
            std::vector<VkLayerProperties> available_layers(layer_count);
            vkEnumerateInstanceLayerProperties(&layer_count, available_layers.data());

            bool layer_supported = false;
            for (auto& layer : available_layers)
                if (strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0)
                    layer_supported = true;

            if (layer_supported)
            {
                layers.push_back("VK_LAYER_KHRONOS_validation");
                extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
                this->log.info("Enabling Vulkan validation layer");
            }
            else
                this->log.warn("Validation requested, but "
                    "VK_LAYER_KHRONOS_validation was not installed");
        }

        VkApplicationInfo app_info {};
        app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app_info.pApplicationName = "Lemon";
        app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
        app_info.pEngineName = "Lemon";
        app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
        app_info.apiVersion = VK_API_VERSION_1_0;

        VkInstanceCreateInfo instance_info {};
        instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instance_info.pApplicationInfo = &app_info;
        instance_info.enabledExtensionCount = (uint32_t)extensions.size();
        instance_info.ppEnabledExtensionNames = extensions.data();
        instance_info.enabledLayerCount = (uint32_t)layers.size();
        instance_info.ppEnabledLayerNames = layers.data();
        if (portability_supported)
            instance_info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;

        vk_check(vkCreateInstance(&instance_info, NULL, &this->instance),
            "vkCreateInstance");

        if (!layers.empty())
        {
            VkDebugUtilsMessengerCreateInfoEXT messenger_info {};
            messenger_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            messenger_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
                | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
                | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
                | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            messenger_info.pfnUserCallback = &vk_context::_debug_callback;
            messenger_info.pUserData = this;

            // Extension commands are not exported by the loader directly, so
            // the entry point must be resolved from the created instance
            auto create_messenger = (PFN_vkCreateDebugUtilsMessengerEXT)
                vkGetInstanceProcAddr(this->instance, "vkCreateDebugUtilsMessengerEXT");
            if (create_messenger)
                vk_check(create_messenger(this->instance, &messenger_info, NULL,
                    &this->debug_messenger), "vkCreateDebugUtilsMessengerEXT");
        }

        this->log.debug("Successfully created Vulkan instance with "
            + std::to_string(extensions.size()) + " surface extensions");
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL vk_context::_debug_callback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT* data,
        void* user_data)
    {
        auto& self = *static_cast<vk_context*>(user_data);

        std::string message = data->pMessage ? data->pMessage : "";
        if (data->pMessageIdName)
            message += " [" + std::string(data->pMessageIdName) + "]";

        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
            self.log.error("Vulkan validation: " + message);
        else
            self.log.warn("Vulkan validation: " + message);

        // Validation messages report driver-detected errors without halting;
        // returning VK_FALSE lets the call continue so remaining errors show
        return VK_FALSE;
    }

    void vk_context::_select_physical_device()
    {
        uint32_t device_count = 0;
        vkEnumeratePhysicalDevices(this->instance, &device_count, NULL);
        if (device_count == 0)
            throw std::runtime_error("No Vulkan-capable physical devices were found; "
                "check that MoltenVK is installed and discoverable");

        std::vector<VkPhysicalDevice> devices(device_count);
        vkEnumeratePhysicalDevices(this->instance, &device_count, devices.data());

        for (auto candidate : devices)
        {
            uint32_t family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, NULL);

            std::vector<VkQueueFamilyProperties> families(family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, families.data());

            for (uint32_t i = 0; i < family_count; i++)
            {
                if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                    continue;

                VkBool32 present_support = VK_FALSE;
                if (vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i,
                    this->surface, &present_support) != VK_SUCCESS)
                    continue;

                if (present_support)
                {
                    this->physical_device = candidate;
                    this->queue_family = i;

                    VkPhysicalDeviceProperties properties;
                    vkGetPhysicalDeviceProperties(candidate, &properties);
                    this->log.info("Using Vulkan device: " + std::string(properties.deviceName));
                    return;
                }
            }
        }

        throw std::runtime_error("No Vulkan device supports both graphics and "
            "presenting to this window's surface");
    }

    void vk_context::_create_logical_device()
    {
        float priority = 1.0f;

        VkDeviceQueueCreateInfo queue_info {};
        queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = this->queue_family;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;

        // VK_KHR_swapchain is universally available where a surface exists;
        // MoltenVK also requires its portability subset extension to be
        // enabled, since it implements a subset of Vulkan on Metal
        std::vector<const char*> device_extensions { "VK_KHR_swapchain" };

        uint32_t property_count = 0;
        vkEnumerateDeviceExtensionProperties(this->physical_device, NULL,
            &property_count, NULL);
        std::vector<VkExtensionProperties> properties(property_count);
        vkEnumerateDeviceExtensionProperties(this->physical_device, NULL,
            &property_count, properties.data());

        for (auto& property : properties)
            // The portability subset constant is in vulkan_beta.h behind a
            // beta guard, so the extension name is spelled directly here
            if (strcmp(property.extensionName, "VK_KHR_portability_subset") == 0)
                device_extensions.push_back("VK_KHR_portability_subset");

        VkDeviceCreateInfo device_info {};
        device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue_info;
        device_info.enabledExtensionCount = (uint32_t) device_extensions.size();
        device_info.ppEnabledExtensionNames = device_extensions.data();

        vk_check(vkCreateDevice(this->physical_device, &device_info, NULL, &this->device),
            "vkCreateDevice");

        vkGetDeviceQueue(this->device, this->queue_family, 0, &this->queue);
    }

    void vk_context::_create_swapchain()
    {
        VkSurfaceCapabilitiesKHR capabilities;
        vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(this->physical_device,
            this->surface, &capabilities), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

        uint32_t format_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(this->physical_device, this->surface,
            &format_count, NULL);
        std::vector<VkSurfaceFormatKHR> formats(format_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(this->physical_device, this->surface,
            &format_count, formats.data());
        if (formats.empty())
            throw std::runtime_error("The window surface supports no swapchain formats");

        // Prefer a plain (non-sRGB) BGRA or RGBA format to match the OpenGL
        // backend's framebuffer handling
        VkSurfaceFormatKHR chosen = formats[0];
        bool matched = false;
        for (auto format : formats)
            if (!matched && (format.format == VK_FORMAT_B8G8R8A8_UNORM
                || format.format == VK_FORMAT_R8G8B8A8_UNORM))
            {
                chosen = format;
                matched = true;
            }

        // The render pass (and every program built against it) is created
        // once against this format; a later recreation which re-selected a
        // different one would leave the new images mismatched with them.
        // Once chosen, keep the format as long as the surface still offers it
        if (this->swapchain_format != VK_FORMAT_UNDEFINED)
        {
            matched = false;
            for (auto format : formats)
                if (format.format == this->swapchain_format)
                {
                    chosen = format;
                    matched = true;
                    break;
                }
            if (!matched)
                this->log.warn("The swapchain format chosen at creation is no "
                    "longer offered by the surface; the new images will not "
                    "match the existing render pass");
        }

        this->swapchain_format = chosen.format;
        this->swapchain_extent = capabilities.currentExtent;
        if (this->swapchain_extent.width == 0xFFFFFFFF)
            this->swapchain_extent = { 1400, 900 };

        uint32_t image_count = capabilities.minImageCount;
        if (image_count < 2)
            image_count = 2;
        if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount)
            image_count = capabilities.maxImageCount;

        VkSwapchainCreateInfoKHR swapchain_info {};
        swapchain_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        swapchain_info.surface = this->surface;
        swapchain_info.minImageCount = image_count;
        swapchain_info.imageFormat = chosen.format;
        swapchain_info.imageColorSpace = chosen.colorSpace;
        swapchain_info.imageExtent = this->swapchain_extent;
        swapchain_info.imageArrayLayers = 1;
        swapchain_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        swapchain_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        swapchain_info.preTransform = capabilities.currentTransform;
        swapchain_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        // FIFO (vsync-locked) is required to be supported everywhere and
        // matches the OpenGL backend's swap interval of one
        swapchain_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        swapchain_info.clipped = VK_TRUE;

        vk_check(vkCreateSwapchainKHR(this->device, &swapchain_info, NULL,
            &this->swapchain), "vkCreateSwapchainKHR");

        uint32_t actual_count = 0;
        vkGetSwapchainImagesKHR(this->device, this->swapchain, &actual_count, NULL);
        this->swapchain_images.resize(actual_count);
        vkGetSwapchainImagesKHR(this->device, this->swapchain,
            &actual_count, this->swapchain_images.data());

        for (auto image : this->swapchain_images)
        {
            VkImageViewCreateInfo view_info {};
            view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view_info.image = image;
            view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format = this->swapchain_format;
            view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            view_info.subresourceRange.levelCount = 1;
            view_info.subresourceRange.layerCount = 1;

            VkImageView view;
            vk_check(vkCreateImageView(this->device, &view_info, NULL, &view),
                "vkCreateImageView");
            this->swapchain_views.push_back(view);
        }

        this->log.debug("Created Vulkan swapchain with "
            + std::to_string(this->swapchain_images.size())
            + " images ("
            + std::to_string(this->swapchain_extent.width) + "x"
            + std::to_string(this->swapchain_extent.height) + ")");
    }

    void vk_context::_destroy_swapchain_objects()
    {
        for (auto framebuffer : this->framebuffers)
            if (framebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(this->device, framebuffer, NULL);
        this->framebuffers.clear();
    }

    bool vk_context::_recreate_swapchain(bool force)
    {
        VkSurfaceCapabilitiesKHR capabilities;
        vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(this->physical_device,
            this->surface, &capabilities),
            "vkGetPhysicalDeviceSurfaceCapabilitiesKHR (recreate)");

        VkExtent2D extent = capabilities.currentExtent;
        if (extent.width == 0xFFFFFFFF)
            extent = this->swapchain_extent;

        // A zero-sized extent (a minimized or fully occluded window) cannot
        // back a swapchain; keep the previous one until the surface has a
        // size again, and let the caller defer frames in the meantime
        if (extent.width == 0 || extent.height == 0)
            return false;

        // A suboptimal chain at the surface's own extent is fully usable;
        // rebuilding every frame would stall the pipeline for no benefit.
        // A forced rebuild (a chain reporting itself out of date) rebuilds
        // even at the same extent, since its backing images are stale
        if (!force && extent.width == this->swapchain_extent.width
            && extent.height == this->swapchain_extent.height)
            return false;

        // Nothing may still read the swapchain images or depth attachment
        vk_check(vkDeviceWaitIdle(this->device),
            "vkDeviceWaitIdle (swapchain recreate)");

        this->log.debug("Recreating the Vulkan swapchain at "
            + std::to_string(extent.width) + "x" + std::to_string(extent.height));

        // Framebuffers, image views, and the swapchain itself; the render
        // pass and pipelines are extent-independent and stay as they are
        this->_destroy_swapchain_objects();
        for (auto view : this->swapchain_views)
            vkDestroyImageView(this->device, view, NULL);
        this->swapchain_views.clear();
        this->swapchain_images.clear();

        vkDestroySwapchainKHR(this->device, this->swapchain, NULL);
        this->swapchain = VK_NULL_HANDLE;

        // The depth attachment must match the new render area
        this->_destroy_depth_buffer();
        this->_create_depth_buffer();

        this->_create_swapchain();
        this->_create_framebuffers();
        return true;
    }

    void vk_context::_destroy_depth_buffer()
    {
        if (this->depth_view != VK_NULL_HANDLE)
        {
            vkDestroyImageView(this->device, this->depth_view, NULL);
            this->depth_view = VK_NULL_HANDLE;
        }
        if (this->depth_image != VK_NULL_HANDLE)
        {
            vkDestroyImage(this->device, this->depth_image, NULL);
            this->depth_image = VK_NULL_HANDLE;
        }
        if (this->depth_memory != VK_NULL_HANDLE)
        {
            vkFreeMemory(this->device, this->depth_memory, NULL);
            this->depth_memory = VK_NULL_HANDLE;
        }
    }

    void vk_context::_create_depth_buffer()
    {
        const VkFormat candidates[] =
        {
            VK_FORMAT_D32_SFLOAT_S8_UINT,
            VK_FORMAT_D32_SFLOAT,
            VK_FORMAT_D24_UNORM_S8_UINT
        };

        this->depth_format = VK_FORMAT_UNDEFINED;
        for (auto candidate : candidates)
        {
            VkFormatProperties properties;
            vkGetPhysicalDeviceFormatProperties(this->physical_device,
                candidate, &properties);

            if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            {
                this->depth_format = candidate;
                break;
            }
        }

        if (this->depth_format == VK_FORMAT_UNDEFINED)
            throw std::runtime_error("No usable depth-stencil format is available");

        VkImageCreateInfo image_info {};
        image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        image_info.imageType = VK_IMAGE_TYPE_2D;
        image_info.extent = { this->swapchain_extent.width, this->swapchain_extent.height, 1 };
        image_info.mipLevels = 1;
        image_info.arrayLayers = 1;
        image_info.format = this->depth_format;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        image_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        image_info.samples = VK_SAMPLE_COUNT_1_BIT;
        image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        vk_check(vkCreateImage(this->device, &image_info, NULL, &this->depth_image),
            "vkCreateImage (depth)");

        VkMemoryRequirements requirements;
        vkGetImageMemoryRequirements(this->device, this->depth_image, &requirements);

        uint32_t memory_type = this->_find_memory_type(requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memory_type == UINT32_MAX)
            throw std::runtime_error("No device-local memory type for the depth buffer");

        VkMemoryAllocateInfo alloc_info {};
        alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc_info.allocationSize = requirements.size;
        alloc_info.memoryTypeIndex = memory_type;

        vk_check(vkAllocateMemory(this->device, &alloc_info, NULL,
            &this->depth_memory), "vkAllocateMemory (depth)");

        vk_check(vkBindImageMemory(this->device, this->depth_image,
            this->depth_memory, 0), "vkBindImageMemory (depth)");

        VkImageViewCreateInfo view_info {};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = this->depth_image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = this->depth_format;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.layerCount = 1;

        vk_check(vkCreateImageView(this->device, &view_info, NULL, &this->depth_view),
            "vkCreateImageView (depth)");
    }

    void vk_context::_create_render_pass()
    {
        VkAttachmentDescription attachments[2] = {};

        attachments[0].format = this->swapchain_format;
        attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        attachments[1].format = this->depth_format;
        attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkAttachmentReference color_reference
            { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkAttachmentReference depth_reference
            { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };

        VkSubpassDescription subpass {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_reference;
        subpass.pDepthStencilAttachment = &depth_reference;

        // External subpass dependency: present and acquire transition the
        // attachments, so the pass must wait for those operations
        VkSubpassDependency dependency {};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
            | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dependency.dstStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
            | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dependency.srcAccessMask = 0;
        dependency.dstAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
            | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo pass_info {};
        pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        pass_info.attachmentCount = 2;
        pass_info.pAttachments = attachments;
        pass_info.subpassCount = 1;
        pass_info.pSubpasses = &subpass;
        pass_info.dependencyCount = 1;
        pass_info.pDependencies = &dependency;

        vk_check(vkCreateRenderPass(this->device, &pass_info, NULL, &this->render_pass),
            "vkCreateRenderPass");
    }

    void vk_context::_create_framebuffers()
    {
        for (auto view : this->swapchain_views)
        {
            VkImageView views[2] = { view, this->depth_view };

            VkFramebufferCreateInfo framebuffer_info {};
            framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebuffer_info.renderPass = this->render_pass;
            framebuffer_info.attachmentCount = 2;
            framebuffer_info.pAttachments = views;
            framebuffer_info.width = this->swapchain_extent.width;
            framebuffer_info.height = this->swapchain_extent.height;
            framebuffer_info.layers = 1;

            VkFramebuffer framebuffer;
            vk_check(vkCreateFramebuffer(this->device, &framebuffer_info, NULL,
                &framebuffer), "vkCreateFramebuffer");
            this->framebuffers.push_back(framebuffer);
        }
    }

    void vk_context::_create_frames()
    {
        VkCommandPoolCreateInfo pool_info {};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = this->queue_family;
        // Frames are recorded fresh every pass, so buffers must be reusable
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

        vk_check(vkCreateCommandPool(this->device, &pool_info, NULL,
            &this->command_pool), "vkCreateCommandPool");

        VkCommandBufferAllocateInfo buffer_info {};
        buffer_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        buffer_info.commandPool = this->command_pool;
        buffer_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        buffer_info.commandBufferCount = frame_slots;

        vk_check(vkAllocateCommandBuffers(this->device, &buffer_info,
            this->command_buffers), "vkAllocateCommandBuffers");

        for (uint32_t i = 0; i < frame_slots; i++)
        {
            VkFenceCreateInfo fence_info {};
            fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;

            vk_check(vkCreateFence(this->device, &fence_info, NULL,
                &this->fences[i]), "vkCreateFence");
            vk_check(vkCreateFence(this->device, &fence_info, NULL,
                &this->acquire_fences[i]), "vkCreateAcquireFence");
        }
    }

    void vk_context::_create_layouts()
    {
        // Each shader buffer index gets its own single-binding descriptor
        // set, mirroring OpenGL's indexed SSBO binding points
        VkDescriptorSetLayoutBinding binding {};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        for (uint32_t i = 0; i < 2; i++)
        {
            VkDescriptorSetLayoutCreateInfo layout_info {};
            layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layout_info.bindingCount = 1;
            layout_info.pBindings = &binding;

            vk_check(vkCreateDescriptorSetLayout(this->device, &layout_info, NULL,
                &this->set_layouts[i]), "vkCreateDescriptorSetLayout");
        }

        VkDescriptorPoolSize pool_size
            { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096 };

        VkDescriptorPoolCreateInfo pool_info {};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        // Sets are released with vkFreeDescriptorSets when their buffer is
        // destroyed; without this flag the pool may not free them
        // individually and the 4096-set budget permanently exhausts
        pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool_info.maxSets = 4096;
        pool_info.poolSizeCount = 1;
        pool_info.pPoolSizes = &pool_size;

        vk_check(vkCreateDescriptorPool(this->device, &pool_info, NULL,
            &this->descriptor_pool), "vkCreateDescriptorPool");

        // Frame time travels in 4 bytes of push constants (see set_float)
        VkPushConstantRange push_range {};
        push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        push_range.offset = 0;
        push_range.size = sizeof(float);

        VkPipelineLayoutCreateInfo layout_info {};
        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 2;
        layout_info.pSetLayouts = this->set_layouts;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &push_range;

        vk_check(vkCreatePipelineLayout(this->device, &layout_info, NULL,
            &this->pipeline_layout), "vkCreatePipelineLayout");
    }

    void vk_context::_begin_frame()
    {
        auto frame = this->current_frame;

        // The previous frame recorded into this slot must fully finish
        // before its command buffer and image are reused; this wait is also
        // where the FIFO present queue paces the loop to the refresh rate,
        // the same wait glfwSwapBuffers performs on the OpenGL backend
        if (this->fences_armed[frame])
        {
            vk_check(vkWaitForFences(this->device, 1, &this->fences[frame],
                VK_TRUE, UINT64_MAX), "vkWaitForFences");
            vkResetFences(this->device, 1, &this->fences[frame]);
            this->fences_armed[frame] = false;
        }

        // A stale surface reported at present time is rebuilt here, before
        // any work is recorded against it.  The rebuild is forced: the chain
        // already declared itself stale, so it must be replaced even when
        // the surface extent has not moved
        if (this->swapchain_dirty)
        {
            if (this->_recreate_swapchain(true))
                this->swapchain_dirty = false;
            else
            {
                // The rebuild was declined (a zero-sized surface while the
                // window is minimized): there is no image to render into,
                // so skip this frame, pace the retry so the loop cannot
                // spin, and keep the flag set for the next frame
                this->log.debug("Skipping Vulkan frame until the surface "
                    "swapchain can be rebuilt");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return;
            }
        }

        // Acquire signals its fence when the image becomes ready; all
        // recording is serialized on this thread, so waiting the fence
        // here directly keeps the image safe to render into without
        // importing semaphores into the render pipeline
        uint32_t image_index = 0;
        VkResult acquired = vkAcquireNextImageKHR(this->device, this->swapchain,
            UINT64_MAX, VK_NULL_HANDLE, this->acquire_fences[frame], &image_index);

        if (acquired == VK_ERROR_OUT_OF_DATE_KHR || acquired == VK_SUBOPTIMAL_KHR)
        {
            // A failed acquire may or may not have signaled its fence; drain
            // it with a bounded wait so the retry's completion is the only
            // signal which can be observed against it
            vkWaitForFences(this->device, 1, &this->acquire_fences[frame],
                VK_TRUE, 1000000000ull);
            vkResetFences(this->device, 1, &this->acquire_fences[frame]);

            // A resize, scale change, or display move can invalidate the
            // swapchain between present and acquire; force a rebuild at the
            // surface's current extent (the chain is already stale even when
            // the extent has not moved) and acquire from the new chain
            if (!this->_recreate_swapchain(true))
            {
                // The rebuild was declined (a zero-sized surface while the
                // window is minimized): there is no usable image to render
                // into, and this acquire's fence signal has already been
                // drained above, so defer frames until the surface has a
                // size again rather than treating this as fatal
                this->swapchain_dirty = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return;
            }

            acquired = vkAcquireNextImageKHR(this->device, this->swapchain,
                UINT64_MAX, VK_NULL_HANDLE, this->acquire_fences[frame], &image_index);

            // Suboptimal state at the surface's current extent is usable;
            // the presentation engine simply performs an extra copy
            if (acquired == VK_SUBOPTIMAL_KHR)
                acquired = VK_SUCCESS;

            if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
            {
                // A rebuilt chain which is still out of date is not
                // recoverable; end the loop rather than spin recreating it
                this->log.error("The Vulkan swapchain went out of date and could "
                    "not be recovered at the surface's current extent; closing");
                this->kill();
                return;
            }
            if (acquired != VK_SUCCESS)
                vk_check(acquired, "vkAcquireNextImageKHR");
        }
        else
            vk_check(acquired, "vkAcquireNextImageKHR");

        vk_check(vkWaitForFences(this->device, 1, &this->acquire_fences[frame],
            VK_TRUE, UINT64_MAX), "vkWaitAcquireFence");
        vkResetFences(this->device, 1, &this->acquire_fences[frame]);

        this->image_indices[frame] = image_index;

        VkCommandBufferBeginInfo begin_info {};
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        vk_check(vkResetCommandBuffer(this->command_buffers[frame], 0),
            "vkResetCommandBuffer");
        vk_check(vkBeginCommandBuffer(this->command_buffers[frame],
            &begin_info), "vkBeginCommandBuffer");

        VkRenderPassBeginInfo pass_info {};
        pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        pass_info.renderPass = this->render_pass;
        pass_info.framebuffer = this->framebuffers[image_index];
        pass_info.renderArea.extent = this->swapchain_extent;
        pass_info.clearValueCount = 2;
        pass_info.pClearValues = this->clear_values;

        vkCmdBeginRenderPass(this->command_buffers[frame],
            &pass_info, VK_SUBPASS_CONTENTS_INLINE);

        // The pipeline declares viewport and scissor as dynamic state, so
        // both must be provided inside every render pass before drawing
        VkViewport viewport {};
        viewport.width = (float) this->swapchain_extent.width;
        viewport.height = (float) this->swapchain_extent.height;
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;
        vkCmdSetViewport(this->command_buffers[frame], 0, 1, &viewport);

        VkRect2D scissor {};
        scissor.offset = { 0, 0 };
        scissor.extent = this->swapchain_extent;
        vkCmdSetScissor(this->command_buffers[frame], 0, 1, &scissor);

        this->recording = true;
        this->frame_open = true;
    }

    void vk_context::abort_open_frame()
    {
        if (!this->frame_open)
            return;

        // Teardown only: the recording may already reference resources being
        // destroyed, and the swapchain itself goes away next, so the image
        // this frame was recording into never needs presenting.  Resources
        // which are destroyed while the chain is alive must instead use
        // finish_open_frame: an acquired image which is never presented
        // strands in the swapchain, and later acquires eventually block
        // forever (this is how the frame loop deadlocked)
        auto command_buffer = this->command_buffers[this->current_frame];

        if (this->recording)
        {
            vkCmdEndRenderPass(command_buffer);
            this->recording = false;
            this->frame_open = false;

            vk_check(vkEndCommandBuffer(command_buffer),
                "vkEndCommandBuffer (abort)");
        }
        this->frame_open = false;

        this->log.debug("Discarded the in-progress Vulkan frame during teardown");
    }

    void vk_context::finish_open_frame()
    {
        if (!this->frame_open)
            return;

        // Submit and present the in-progress frame rather than discarding
        // it: every image acquired from the swapchain must be presented
        // exactly once before the next acquire, and the submitted recording
        // becomes safe to destroy referenced objects against once the
        // caller's vkDeviceWaitIdle retires it
        this->_end_and_present_frame();
    }

    void vk_context::free_descriptor_set(VkDescriptorSet set)
    {
        if (set == VK_NULL_HANDLE || this->descriptor_pool == VK_NULL_HANDLE)
            return;

        auto freed = vkFreeDescriptorSets(this->device, this->descriptor_pool,
            1, &set);
        if (freed != VK_SUCCESS)
            this->log.warn("vkFreeDescriptorSets failed while releasing a "
                "buffer's descriptor set");
    }

    void vk_context::_end_and_present_frame()
    {
        // A skipped or failed _begin_frame leaves nothing to submit; the
        // command buffer for this slot was already submitted last cycle
        // and must not be resubmitted with its one-time-submit flag set
        if (!this->frame_open)
            return;

        auto frame = this->command_buffers[this->current_frame];

        // The frame state is cleared before any checked call: if ending or
        // submitting fails and unwinds, teardown must not attempt to end
        // this command buffer a second time
        vkCmdEndRenderPass(frame);
        this->recording = false;
        this->frame_open = false;

        vk_check(vkEndCommandBuffer(frame), "vkEndCommandBuffer");

        VkSubmitInfo submit_info {};
        submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit_info.commandBufferCount = 1;
        submit_info.pCommandBuffers = &frame;

        vk_check(vkQueueSubmit(this->queue, 1, &submit_info,
            this->fences[this->current_frame]), "vkQueueSubmit");
        this->fences_armed[this->current_frame] = true;

        uint32_t image_index = this->image_indices[this->current_frame];

        VkPresentInfoKHR present_info {};
        present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present_info.swapchainCount = 1;
        present_info.pSwapchains = &this->swapchain;
        present_info.pImageIndices = &image_index;

        VkResult presented = vkQueuePresentKHR(this->queue, &present_info);
        if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR)
        {
            // Rendering continues on the current chain; the next begin
            // rebuilds it at the surface's current extent if the size moved
            this->swapchain_dirty = true;
        }
        else
            vk_check(presented, "vkQueuePresentKHR");

        // Advance the ring; the new slot's previous frame is waited on in
        // _begin_frame, immediately before that slot's buffers are reused
        this->current_frame = (this->current_frame + 1) % frame_slots;
    }

    uint32_t vk_context::_find_memory_type(uint32_t type_bits,
        VkMemoryPropertyFlags properties) const
    {
        VkPhysicalDeviceMemoryProperties memory_properties;
        vkGetPhysicalDeviceMemoryProperties(this->physical_device, &memory_properties);

        for (uint32_t i = 0; i < memory_properties.memoryTypeCount; i++)
            if ((type_bits & (1 << i))
                && (memory_properties.memoryTypes[i].propertyFlags & properties) == properties)
                return i;

        return UINT32_MAX;
    }
}
