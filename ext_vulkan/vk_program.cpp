#include "vk_program.h"

#include <cstring>

#include "shaderc/shaderc.h"

namespace lemon
{
    vk_program::vk_program(std::shared_ptr<context> in_context,
        std::string src_vert,
        std::string src_frag) : shader_program(in_context)
    {
        this->vk_ctx = static_cast<vk_context*>(in_context.get());

        // GLSL compilation is pure CPU work; it runs on the calling thread,
        // which keeps the context thread free while the shaders compile
        auto vert_spv = this->_compile(src_vert, shaderc_vertex_shader, "shader.vert");
        auto frag_spv = this->_compile(src_frag, shaderc_fragment_shader, "shader.frag");

        in_context->perform([&]()
        {
            this->_create_pipeline(vert_spv, frag_spv);
        }, true);
    }

    vk_program::~vk_program()
    {
        // Queued and waited: pipelines may be referenced by in-flight
        // command buffers, which must finish before teardown.  Wrapped
        // because a teardown which races the context worker's shutdown is
        // refused with worker_closed, and this destructor is noexcept
        try
        {
            in_context->perform([&]()
            {
                // The frame being recorded may already bind this pipeline;
                // finish (submit and present) it so the recording becomes
                // submitted work - which the drain below retires - and the
                // swapchain image it holds is released rather than stranded
                this->vk_ctx->finish_open_frame();

                // Pipelines and shader modules may be referenced by
                // in-flight command buffers; nothing is destroyed until
                // the device is idle
                vkDeviceWaitIdle(this->vk_ctx->get_device());

                if (this->pipeline != VK_NULL_HANDLE)
                    vkDestroyPipeline(this->vk_ctx->get_device(), this->pipeline, NULL);
                if (this->vertex_module != VK_NULL_HANDLE)
                    vkDestroyShaderModule(this->vk_ctx->get_device(), this->vertex_module, NULL);
                if (this->fragment_module != VK_NULL_HANDLE)
                    vkDestroyShaderModule(this->vk_ctx->get_device(), this->fragment_module, NULL);
            }, true);
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not destroy Vulkan program resources: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while destroying Vulkan program resources");
        }
    }

    void vk_program::use()
    {
        in_context->perform([this]()
        {
            auto command_buffer = this->vk_ctx->get_command_buffer();
            if (command_buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to activate a program with no Vulkan frame open");
                return;
            }

            vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                this->pipeline);
        });
    }

    void vk_program::set_float(const std::string& name, float value)
    {
        if (name != "time")
        {
            this->log.warn("Uniform '" + name + "' has no Vulkan push constant mapping");
            return;
        }

        in_context->perform([=, this]()
        {
            auto command_buffer = this->vk_ctx->get_command_buffer();
            if (command_buffer == VK_NULL_HANDLE)
            {
                this->log.error("Attempted to set a push constant with no Vulkan frame open");
                return;
            }

            vkCmdPushConstants(command_buffer, this->vk_ctx->get_pipeline_layout(),
                VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float), &value);
        });
    }

    std::vector<uint32_t> vk_program::_compile(const std::string& source,
        int shader_kind, const char* file_name)
    {
        shaderc_compiler_t compiler = shaderc_compiler_initialize();
        shaderc_compile_options_t options = shaderc_compile_options_initialize();

        shaderc_compile_options_set_target_env(options,
            shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_0);
        shaderc_compile_options_set_optimization_level(options,
            shaderc_optimization_level_performance);

        // Tells the shared GLSL sources to use the Vulkan dialect branches
        shaderc_compile_options_add_macro_definition(options,
            "LEMON_VULKAN", 12, "1", 1);

        shaderc_compilation_result_t result = shaderc_compile_into_spv(compiler,
            source.c_str(), source.length(), (shaderc_shader_kind)shader_kind,
            file_name, "main", options);

        auto status = shaderc_result_get_compilation_status(result);
        const char* messages = shaderc_result_get_error_message(result);

        if (messages && messages[0] != '\0')
        {
            std::string report(messages);
            if (status == shaderc_compilation_status_success)
                this->log.debug("Shader compile notes for " + std::string(file_name)
                    + ":\n" + report);
            else
                this->log.error("SHADER COMPILE ERROR for " + std::string(file_name)
                    + ":\n" + report);
        }

        if (status != shaderc_compilation_status_success)
        {
            shaderc_result_release(result);
            shaderc_compile_options_release(options);
            shaderc_compiler_release(compiler);

            throw std::runtime_error("Shader compilation to SPIR-V failed for "
                + std::string(file_name));
        }

        const char* bytes = (const char*)shaderc_result_get_bytes(result);
        size_t length = shaderc_result_get_length(result);

        std::vector<uint32_t> spv(length / sizeof(uint32_t));
        std::memcpy(spv.data(), bytes, length);

        shaderc_result_release(result);
        shaderc_compile_options_release(options);
        shaderc_compiler_release(compiler);

        this->log.info("Shader compiled to SPIR-V with no error messages: "
            + std::string(file_name));
        return spv;
    }

    void vk_program::_create_pipeline(const std::vector<uint32_t>& vert_spv,
        const std::vector<uint32_t>& frag_spv)
    {
        VkShaderModuleCreateInfo module_info {};
        module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;

        module_info.codeSize = vert_spv.size() * sizeof(uint32_t);
        module_info.pCode = vert_spv.data();
        vk_check(vkCreateShaderModule(this->vk_ctx->get_device(), &module_info, NULL,
            &this->vertex_module), "vkCreateShaderModule (vertex)");

        module_info.codeSize = frag_spv.size() * sizeof(uint32_t);
        module_info.pCode = frag_spv.data();
        vk_check(vkCreateShaderModule(this->vk_ctx->get_device(), &module_info, NULL,
            &this->fragment_module), "vkCreateShaderModule (fragment)");

        VkPipelineShaderStageCreateInfo stages[2] = {};

        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = this->vertex_module;
        stages[0].pName = "main";

        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = this->fragment_module;
        stages[1].pName = "main";

        // Vertex pulling: all vertex data is read from the bound mesh buffer,
        // so there is no vertex input state at all
        VkPipelineVertexInputStateCreateInfo vertex_input {};
        vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

        VkPipelineInputAssemblyStateCreateInfo input_assembly {};
        input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo viewport_state {};
        viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport_state.viewportCount = 1;
        viewport_state.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterizer {};
        rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
        rasterizer.cullMode = VK_CULL_MODE_NONE;
        rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterizer.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisampling {};
        multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depth_stencil {};
        depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depth_stencil.depthTestEnable = VK_TRUE;
        depth_stencil.depthWriteEnable = VK_TRUE;
        depth_stencil.depthCompareOp = VK_COMPARE_OP_LESS;

        VkPipelineColorBlendAttachmentState blend_attachment {};
        blend_attachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
            | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        blend_attachment.blendEnable = VK_FALSE;

        VkPipelineColorBlendStateCreateInfo blending {};
        blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blending.attachmentCount = 1;
        blending.pAttachments = &blend_attachment;

        const VkDynamicState dynamic_states[] =
            { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };

        VkPipelineDynamicStateCreateInfo dynamic {};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamic_states;

        VkGraphicsPipelineCreateInfo pipeline_info {};
        pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipeline_info.stageCount = 2;
        pipeline_info.pStages = stages;
        pipeline_info.pVertexInputState = &vertex_input;
        pipeline_info.pInputAssemblyState = &input_assembly;
        pipeline_info.pViewportState = &viewport_state;
        pipeline_info.pRasterizationState = &rasterizer;
        pipeline_info.pMultisampleState = &multisampling;
        pipeline_info.pDepthStencilState = &depth_stencil;
        pipeline_info.pColorBlendState = &blending;
        pipeline_info.pDynamicState = &dynamic;
        pipeline_info.layout = this->vk_ctx->get_pipeline_layout();
        pipeline_info.renderPass = this->vk_ctx->get_render_pass();
        pipeline_info.subpass = 0;

        vk_check(vkCreateGraphicsPipelines(this->vk_ctx->get_device(), VK_NULL_HANDLE,
            1, &pipeline_info, NULL, &this->pipeline), "vkCreateGraphicsPipelines");

        this->log.debug("Successfully created Vulkan graphics pipeline");
    }
}
