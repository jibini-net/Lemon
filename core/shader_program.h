#pragma once

#include <string>

#include "logger.h"
#include "resource.h"

namespace lemon
{
    class shader_program : public resource
    {
    protected:
        logger log { "Shader Program" };

    public:
        shader_program(std::shared_ptr<context> in_context) : resource(in_context)
        { }

        virtual ~shader_program()
        { }

        /**
         * Activates this program's pipeline for subsequent draws issued
         * through the owning context.
         * 
         * @brief Binds this program as the active render pipeline.
         */
        virtual void use()
        { }

        /**
         * Sets a named floating-point uniform value.  Backends are free to
         * map named uniforms to whichever mechanism suits the API (OpenGL
         * uniform locations, Vulkan push constants, etc.).
         * 
         * @brief Sets a single named float uniform of this program.
         * @param name Name of the uniform as declared in the shaders.
         * @param value Value to apply to the uniform.
         */
        virtual void set_float(const std::string& name, float value)
        { }
    };
}