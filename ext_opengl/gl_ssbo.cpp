#include "gl_ssbo.h"

namespace lemon
{
    gl_ssbo::gl_ssbo(std::shared_ptr<context> in_context, int index) : shader_buffer(in_context)
    {
        this->index = index;

        this->in_context->perform([&]()
        {
            glGenBuffers(1, &this->pointer);
        }, true);
    }

    gl_ssbo::~gl_ssbo()
    {
        // Wrapped because this destructor is implicitly noexcept and the call
        // below rethrows on the caller's thread whatever the task threw: a GL
        // deletion which fails would end the process in std::terminate part-way
        // through a shutdown which is already unwinding.  The resource keeps the
        // context alive through a shared_ptr, so this worker cannot be closed
        // under it; the transport itself is the hazard
        try
        {
            this->in_context->perform([&]()
            {
                glBindBufferBase(buffer_type, index, GL_NONE);
                glDeleteBuffers(1, &this->pointer);
            }, true);
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not delete the shader buffer on the context "
                "thread: " + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while deleting the shader buffer on the context thread");
        }
    }

    void* gl_ssbo::map(bool read, bool write)
    {
        GLenum access;

        if (read && write)
            access = GL_READ_WRITE;
        else if (read)
            access = GL_READ_ONLY;
        else if (write)
            access = GL_WRITE_ONLY;
        else
        {
            this->log.error("Attempted to map a buffer with neither read nor write enabled");
            return nullptr;
        }

        void*& mapped = this->mapped;
        this->in_context->perform([&]()
        {
            if (mapped == nullptr)
            {
                glBindBuffer(buffer_type, pointer);
                mapped = glMapBuffer(buffer_type, access);
            }
        }, true);
        
        return mapped;
    }

    void gl_ssbo::unmap()
    {
        auto buffer_type = this->buffer_type;
        auto pointer = this->pointer;
        // Waited through completion: the task clears this buffer's map
        // state, so it must not run after the buffer (or a concurrent
        // re-map on the caller's thread) has moved on
        this->in_context->perform([=, this]()
        {
            if (this->mapped != nullptr)
            {
                glBindBuffer(buffer_type, pointer);
                glUnmapBuffer(buffer_type);
                this->mapped = nullptr;
            }
        }, true);
    }

    void gl_ssbo::put(void* data, int size)
    {
        auto buffer_type = this->buffer_type;
        auto buffer_usage = this->buffer_usage;
        auto pointer = this->pointer;

        this->in_context->perform([=]()
        {
            glBindBuffer(buffer_type, pointer);
            glBufferData(buffer_type, size, data, buffer_usage);
        }, true);
    }

    void gl_ssbo::bind_base()
    {
        auto buffer_type = this->buffer_type;
        auto index = this->index;
        auto pointer = this->pointer;

        this->in_context->perform([=]()
        {
            glBindBufferBase(buffer_type, index, pointer);
        });
    }
}