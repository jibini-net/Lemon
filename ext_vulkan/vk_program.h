#pragma once

#include <vector>

#include "ext_vulkan.h"
#include "vk_context.h"

#include "core/shader_program.h"
#include "core/context.h"

namespace lemon
{
    /**
     * A Vulkan graphics program: GLSL sources are compiled to SPIR-V by
     * shaderc at construction, then bound into a graphics pipeline over the
     * owning context's shared render pass and pipeline layout.
     */
    class vk_program : public shader_program
    {
        protected:
            vk_context* vk_ctx;

            VkShaderModule vertex_module = VK_NULL_HANDLE;
            VkShaderModule fragment_module = VK_NULL_HANDLE;
            VkPipeline pipeline = VK_NULL_HANDLE;

            std::vector<uint32_t> _compile(const std::string& source,
                int shader_kind, const char* file_name);

            void _create_pipeline(const std::vector<uint32_t>& vert_spv,
                const std::vector<uint32_t>& frag_spv);

        public:
            vk_program(std::shared_ptr<context> in_context,
                std::string src_vert, std::string src_frag);

            ~vk_program();

            void use() override;

            void set_float(const std::string& name, float value) override;
    };
}
