#pragma once

#include <atomic>
#include <vector>

#include "vulkan/vulkan.h"
#include "GLFW/glfw3.h"

#include "vk_util.h"

#include "ext_glfw/ext_glfw.h"

#include "core/context.h"

namespace lemon
{
    /**
     * Managed Vulkan context built on a GLFW window (created with
     * GLFW_NO_API), a surface provided by the platform (on macOS this is
     * MoltenVK's Metal-backed surface), and a swapchain with a fixed number
     * of frames in flight.
     * 
     * All Vulkan work is funneled through the context's dedicated worker
     * thread (core/context.h), so draw, bind, and present tasks submitted
     * from other threads are serialized in queue order.  A command buffer
     * with an open render pass is recorded into while a frame is being
     * built, and is closed, submitted, and presented by update().
     */
    class vk_context : public context
    {
    public:
        /**
         * @brief Number of distinct shader buffer descriptor sets this
         *      context's pipeline layout supports (buffer indices must be
         *      less than this value).
         */
        static constexpr uint32_t set_count = 2;

    private:
        /**
         * @brief Keep at least one global GLFW context alive.
         */
        glfw_context global_glfw;

        /**
         * @brief The GLFW window associated with this context.
         */
        GLFWwindow* window_handle = nullptr;

        /**
         * @brief Registration key for this window's close-request poll,
         *      which the GLFW poll loop runs on the main thread (see
         *      glfw_context::add_close_poll).
         */
        int close_poll_key = -1;

        /**
         * @brief Vulkan-context-specific logger instance.
         */
        logger log { "Vulkan" };

        /**
         * @brief A static flag of whether this context should close.
         */
        std::atomic<bool> should_close { false };

        // Core instance / device objects
        VkInstance instance = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkPhysicalDevice physical_device = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        uint32_t queue_family = 0;
        VkQueue queue = VK_NULL_HANDLE;

        // Swapchain and its views
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        std::vector<VkImage> swapchain_images;
        std::vector<VkImageView> swapchain_views;
        VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
        VkExtent2D swapchain_extent { 0, 0 };

        // Single shared depth attachment for all framebuffers
        VkImage depth_image = VK_NULL_HANDLE;
        VkDeviceMemory depth_memory = VK_NULL_HANDLE;
        VkImageView depth_view = VK_NULL_HANDLE;
        VkFormat depth_format = VK_FORMAT_UNDEFINED;

        // Render pass and one framebuffer per swapchain image
        VkRenderPass render_pass = VK_NULL_HANDLE;
        std::vector<VkFramebuffer> framebuffers;

        // Frame ring: one command buffer and fence per slot; an image index
        // records which swapchain image each slot is currently recording to
        static constexpr uint32_t frame_slots = 2;
        VkCommandPool command_pool = VK_NULL_HANDLE;
        VkCommandBuffer command_buffers[frame_slots] = {};
        VkFence fences[frame_slots] = {};
        VkFence acquire_fences[frame_slots] = {};
        bool fences_armed[frame_slots] = {};
        uint32_t image_indices[frame_slots] = {};
        uint32_t current_frame = 0;
        bool recording = false;
        bool frame_open = false;
        bool swapchain_dirty = false;

        // Shared pipeline layout: descriptor set 0 holds the mesh buffer,
        // descriptor set 1 holds the bodies buffer, and 4 bytes of push
        // constants carry the frame time
        VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
        VkDescriptorSetLayout set_layouts[set_count] = {};
        VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;

        // Fixed state matching the OpenGL backend (dark amber clear)
        VkClearValue clear_values[2];

        // Optional validation messenger, created when LEMON_VK_VALIDATE is set
        VkDebugUtilsMessengerEXT debug_messenger = VK_NULL_HANDLE;

        static VKAPI_ATTR VkBool32 VKAPI_CALL _debug_callback(
            VkDebugUtilsMessageSeverityFlagBitsEXT severity,
            VkDebugUtilsMessageTypeFlagsEXT type,
            const VkDebugUtilsMessengerCallbackDataEXT* data,
            void* user_data);

        void _create_instance();
        void _select_physical_device();
        void _create_logical_device();
        void _create_swapchain();
        void _destroy_swapchain_objects();
        bool _recreate_swapchain(bool force = false);
        void _create_depth_buffer();
        void _destroy_depth_buffer();
        void _create_render_pass();
        void _create_framebuffers();
        void _create_frames();
        void _create_layouts();

        void _begin_frame();
        void _end_and_present_frame();

        uint32_t _find_memory_type(uint32_t type_bits,
            VkMemoryPropertyFlags properties) const;

    public:
        /**
         * @brief Construct a new Vulkan context with its window and swapchain.
         */
        vk_context();

        /**
         * @brief Destroy the Vulkan context and associated window/resources.
         */
        ~vk_context();

        /**
         * @brief Submits and presents the current frame, then begins the next.
         */
        void update();

        /**
         * @brief Checks whether this context is currently alive.
         * 
         * @return true If this context is still active and alive.
         * @return false If this context should be shut down.
         */
        bool is_alive();

        /**
         * @brief Marks that the context is inactive and should be shut down.
         */
        void kill();

        /**
         * @brief Records a draw of vertex_count vertices in the open frame.
         */
        void draw(unsigned int vertex_count);

        // Accessors for context-linked resources (vk_program, vk_ssbo)

        /**
         * @brief The logical device owned by this context.
         */
        VkDevice get_device() const
        { return this->device; }

        /**
         * @brief The physical device backing this context.
         */
        VkPhysicalDevice get_physical_device() const
        { return this->physical_device; }

        /**
         * @brief The command buffer being recorded for the current frame,
         *      or VK_NULL_HANDLE when no frame is open.  Must be called from
         *      a task running on the context thread.
         */
        VkCommandBuffer get_command_buffer() const
        { return this->recording ? this->command_buffers[this->current_frame] : VK_NULL_HANDLE; }

        /**
         * @brief Whether a frame is currently open (its command buffer may
         *      already reference context-linked resources).  Resources which
         *      recorded into the open frame must not be replaced while it is
         *      open, since it would then reference destroyed objects.
         */
        bool is_frame_open() const
        { return this->frame_open; }

        /**
         * @brief Ends the in-progress frame's recording without submitting
         *      or presenting it.  Only for context teardown, where the
         *      swapchain itself is about to be destroyed so the acquired
         *      image never needs to be released back to the presentation
         *      engine.  Resources must instead finish their frames (see
         *      finish_open_frame): a swapchain image may only be reacquired
         *      after it has been presented, and stranded images eventually
         *      block every later acquire forever.  Must be called from the
         *      context thread.
         */
        void abort_open_frame();

        /**
         * @brief Submits and presents the in-progress frame, if one is open.
         *
         * Resource destructors call this before destroying objects the open
         * frame's recording may already reference: the recording is retired
         * by submission (vkDeviceWaitIdle then covers it), and the swapchain
         * image it was recording into is released back to the presentation
         * engine so the next acquire can take it.  Must be called from the
         * context thread.
         */
        void finish_open_frame();

        /**
         * @brief Releases a descriptor set previously returned by
         *      allocate_descriptor_set().  Called from the context thread
         *      when a buffer's storage is replaced or destroyed; skipping
         *      this permanently strands the set, and the context's
         *      descriptor pool has a fixed set budget which exhausted
         *      allocations would then fail forever.
         */
        void free_descriptor_set(VkDescriptorSet set);

        /**
         * @brief The pipeline layout shared by all programs of this context.
         */
        VkPipelineLayout get_pipeline_layout() const
        { return this->pipeline_layout; }

        /**
         * @brief The render pass all programs of this context draw within.
         */
        VkRenderPass get_render_pass() const
        { return this->render_pass; }

        /**
         * @brief The descriptor set layout for a shader buffer index.
         */
        VkDescriptorSetLayout get_set_layout(unsigned int index) const
        { return this->set_layouts[index]; }

        /**
         * @brief Index of a host-visible, host-coherent device memory type.
         */
        uint32_t find_host_visible_memory_type(uint32_t type_bits) const;

        /**
         * @brief Allocates and writes a descriptor set binding the given
         *      buffer at the given shader buffer index.  Called from the
         *      context thread during buffer binds.
         */
        VkDescriptorSet allocate_descriptor_set(unsigned int set_index,
            VkBuffer buffer, VkDeviceSize size);
    };
}
