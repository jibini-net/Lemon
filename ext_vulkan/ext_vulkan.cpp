#include "ext_vulkan.h"

namespace lemon
{
    std::shared_ptr<context> ext_vulkan::create_context()
    {
        return std::shared_ptr<context>(new vk_context());
    }

    std::shared_ptr<shader_program> ext_vulkan::create_program(
        std::shared_ptr<context> in_context,
        std::string vert_src, 
        std::string frag_src)
    {
        return std::shared_ptr<shader_program>(new vk_program(in_context, vert_src, frag_src));
    }

    std::shared_ptr<shader_buffer> ext_vulkan::create_buffer(
        std::shared_ptr<context> in_context,
        unsigned int index)
    {
        return std::shared_ptr<shader_buffer>(new vk_ssbo(in_context, index));
    }
}
