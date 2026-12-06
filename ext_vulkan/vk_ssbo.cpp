#include "vk_ssbo.h"

#include <cstring>

namespace lemon
{
    vk_ssbo::vk_ssbo(std::shared_ptr<context> in_context, int index)
        : shader_buffer(in_context)
    {
        this->index = index;
        this->vk_ctx = static_cast<vk_context*>(in_context.get());
    }

    vk_ssbo::~vk_ssbo()
    {
        // Queued and waited so the GPU is never reading storage which is
        // about to be released underneath it.  Wrapped because a teardown
        // which races the context worker's shutdown is refused with
        // worker_closed, and this destructor is implicitly noexcept
        try
        {
            in_context->perform([&]()
            {
                // The frame still being recorded may already bind this
                // buffer's descriptor set; vkDeviceWaitIdle cannot retire
                // commands which were only recorded, not submitted, so the
                // in-progress frame is discarded before its storage goes
                this->vk_ctx->abort_open_frame();

                // The frame ring can still hold submitted frames binding
                // this buffer; nothing may be destroyed until they finish
                vk_check(vkDeviceWaitIdle(this->vk_ctx->get_device()),
                    "vkDeviceWaitIdle (buffer destruction)");

                this->_destroy_storage();
            }, true);
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not destroy Vulkan buffer storage: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while destroying Vulkan buffer storage");
        }
    }

    void* vk_ssbo::map(bool read, bool write)
    {
        if (!read && !write)
        {
            this->log.error("Attempted to map a buffer with neither read nor write enabled");
            return nullptr;
        }

        // Resolved on the context thread so the mapping cannot be observed
        // mid-realloc by a concurrent put(); the returned pointer stays
        // valid only until the next put() resizes this buffer
        void* result = nullptr;
        this->in_context->perform([&]()
        {
            if (this->buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to map a Vulkan buffer with no storage "
                    "allocated; call put() first to establish the buffer size");
                return;
            }

            // The mapping is established at allocation and host-coherent,
            // so map/unmap are trivial here
            result = this->mapped;
        }, true);

        return result;
    }

    void vk_ssbo::unmap()
    {
        // Mapping stays live for the buffer's lifetime; coherence is handled
        // by VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
    }

    void vk_ssbo::put(void* data, int size)
    {
        this->in_context->perform([&]()
        {
            // The frame ring provides no synchronization for host writes,
            // so drain the GPU before overwriting (or reallocating) storage
            // a recently-submitted frame may still be reading.  Fine for
            // load-time updates; per-frame buffer updates would want a
            // small rotation of backing buffers instead
            vk_check(vkDeviceWaitIdle(this->vk_ctx->get_device()),
                "vkDeviceWaitIdle (buffer update)");

            if (!this->_ensure_size((VkDeviceSize)size))
                return; // storage left as-is; the upload is skipped
            std::memcpy(this->mapped, data, (size_t)size);
        }, true);
    }

    void vk_ssbo::bind_base()
    {
        this->in_context->perform([&]()
        {
            // The context only builds descriptor set layouts for the two
            // shader indices its pipeline layout declares
            if (this->index < 0
                || (uint32_t)this->index >= vk_context::set_count)
            {
                this->log.error("Attempted to bind a buffer at unsupported "
                    "shader index " + std::to_string(this->index));
                return;
            }

            if (this->buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to bind a Vulkan buffer with no storage allocated");
                return;
            }

            if (this->set == VK_NULL_HANDLE)
                this->set = this->vk_ctx->allocate_descriptor_set(
                    (unsigned int)this->index, this->buffer, this->size);

            auto command_buffer = this->vk_ctx->get_command_buffer();
            if (command_buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to bind a buffer with no Vulkan frame open");
                return;
            }

            vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                this->vk_ctx->get_pipeline_layout(), (uint32_t)this->index,
                1, &this->set, 0, NULL);
        });
    }

    bool vk_ssbo::_ensure_size(VkDeviceSize size)
    {
        if (this->buffer != VK_NULL_HANDLE && size <= this->size)
            return true;

        // Replacing an allocated buffer's storage can strand a descriptor
        // set already bound into the frame the context is currently
        // recording, which would then reference a destroyed VkBuffer;
        // refuse the resize while a frame is open.  A first allocation is
        // safe: no frame can reference storage which did not exist yet
        if (this->buffer != VK_NULL_HANDLE && this->vk_ctx->is_frame_open())
        {
            this->log.error("Cannot resize a Vulkan shader buffer while a "
                "frame is open; the in-flight frame still uses the old storage");
            return false;
        }

        this->_destroy_storage();
        this->size = size;

        VkBufferCreateInfo buffer_info {};
        buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buffer_info.size = size;
        buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        vk_check(vkCreateBuffer(this->vk_ctx->get_device(), &buffer_info, NULL,
            &this->buffer), "vkCreateBuffer");

        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(this->vk_ctx->get_device(), this->buffer,
            &requirements);

        uint32_t memory_type = this->vk_ctx->find_host_visible_memory_type(
            requirements.memoryTypeBits);

        VkMemoryAllocateInfo alloc_info {};
        alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc_info.allocationSize = requirements.size;
        alloc_info.memoryTypeIndex = memory_type;

        vk_check(vkAllocateMemory(this->vk_ctx->get_device(), &alloc_info, NULL,
            &this->memory), "vkAllocateMemory");

        vk_check(vkBindBufferMemory(this->vk_ctx->get_device(), this->buffer,
            this->memory, 0), "vkBindBufferMemory");

        vk_check(vkMapMemory(this->vk_ctx->get_device(), this->memory, 0,
            VK_WHOLE_SIZE, 0, &this->mapped), "vkMapMemory");

        return true;
    }

    void vk_ssbo::_destroy_storage()
    {
        // Any descriptor set built on this storage is stale once it is gone;
        // it is rebuilt against the new buffer (or refused) by bind_base
        this->set = VK_NULL_HANDLE;

        if (this->mapped != nullptr)
        {
            vkUnmapMemory(this->vk_ctx->get_device(), this->memory);
            this->mapped = nullptr;
        }

        if (this->memory != VK_NULL_HANDLE)
        {
            vkFreeMemory(this->vk_ctx->get_device(), this->memory, NULL);
            this->memory = VK_NULL_HANDLE;
        }

        if (this->buffer != VK_NULL_HANDLE)
        {
            vkDestroyBuffer(this->vk_ctx->get_device(), this->buffer, NULL);
            this->buffer = VK_NULL_HANDLE;
        }

        // Descriptor sets are reclaimed with the context's descriptor pool;
        // only the stale handle needs clearing here
        this->set = VK_NULL_HANDLE;
    }
}
