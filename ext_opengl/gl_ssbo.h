#pragma once

#include "ext_opengl.h"
#include "gl_context.h"

#include "core/shader_buffer.h"
#include "core/context.h"
#include "ext_glfw/ext_glfw.h"

namespace lemon
{
    class gl_ssbo : public shader_buffer
    {
        protected:
            GLuint pointer;

            int index;

            GLenum buffer_type = GL_SHADER_STORAGE_BUFFER;

            GLenum buffer_usage = GL_DYNAMIC_COPY;

            void* mapped = nullptr;

        public:
            gl_ssbo(std::shared_ptr<context> in_context, int index);

            ~gl_ssbo();

            void* map(bool read, bool write) override;

            void unmap() override;

            void put(void* data, int size) override;

            void bind_base() override;
    };
}