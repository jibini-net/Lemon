#pragma once

#include <stdexcept>
#include <string>

#include "vulkan/vulkan.h"

namespace lemon
{
    /**
     * Throws a descriptive runtime error when a Vulkan call fails.  The
     * application layer catches these at the same boundary it catches OpenGL
     * extension failures, so no Vulkan call site needs its own handling.
     * 
     * @brief Validates a VkResult and throws on failure.
     * @param result Result code returned by the Vulkan call.
     * @param operation Name of the operation which returned the result.
     */
    inline void vk_check(VkResult result, const std::string& operation)
    {
        if (result != VK_SUCCESS)
            throw std::runtime_error(operation + " failed (Vulkan result "
                + std::to_string((int)result) + ")");
    }
}
