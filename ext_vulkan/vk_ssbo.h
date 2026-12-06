#pragma once

#include "ext_vulkan.h"
#include "vk_context.h"

#include "core/shader_buffer.h"
#include "core/context.h"

namespace lemon
{
    /**
     * A Vulkan storage buffer, equivalent to the indexed SSBOs of the OpenGL
     * backend.  The buffer is host-visible and host-coherent, so mapped
     * writes land directly in memory the GPU reads.
     * 
     * Vulkan requires a buffer's size at creation, unlike OpenGL's glBufferData
     * resizes; the buffer is therefore allocated (or re-allocated, if a put()
     * exceeds the current size) on first data submission.
     */
    class vk_ssbo : public shader_buffer
    {
        protected:
            vk_context* vk_ctx;

            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkDeviceSize size = 0;

            // Persistent host mapping; coherent, so no flush needed on writes
            void* mapped = nullptr;

            int index;

            // Descriptor set written for the current buffer; recreated
            // whenever the buffer itself is re-allocated
            VkDescriptorSet set = VK_NULL_HANDLE;

            bool _ensure_size(VkDeviceSize size);
            void _destroy_storage();

        public:
            vk_ssbo(std::shared_ptr<context> in_context, int index);

            ~vk_ssbo();

            void* map(bool read, bool write) override;

            void unmap() override;

            void put(void* data, int size) override;

            void bind_base() override;
    };
}
