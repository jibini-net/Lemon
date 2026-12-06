#pragma once

#include "core/extension.h"

#include "vk_context.h"
#include "vk_ssbo.h"
#include "vk_program.h"

namespace lemon
{
    /**
     * Vulkan rendering extension.  On macOS the Vulkan loader dispatches to
     * MoltenVK, which translates Vulkan to Metal; on other platforms it uses
     * the system's native Vulkan driver.
     */
    class ext_vulkan : public extension
    {
        public:
            std::shared_ptr<context> create_context();

            std::shared_ptr<shader_program> create_program(
                std::shared_ptr<context> in_context,
                std::string vert_src,
                std::string frag_src);

            std::shared_ptr<shader_buffer> create_buffer(
                std::shared_ptr<context> in_context,
                unsigned int index);
    };
}
