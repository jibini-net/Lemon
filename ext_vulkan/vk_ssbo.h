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
     *
     * map() drains the device (a full vkDeviceWaitIdle) so no in-flight
     * recording can read storage while it is being written; suitable for
     * load-time edits, but mapping every frame would serialize the frame ring.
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

            // A put() which grows the buffer while a frame is open presents
            // that partial frame first (a visible early present) and drains
            // the device, since Vulkan cannot resize storage an in-flight
            // recording references; the rest of the tick's draws are then
            // dropped with "no frame open".  Size buffers up front, or put
            // before the tick's first draw, to avoid the flush
            void put(void* data, int size) override;

            void bind_base() override;
    };
}
