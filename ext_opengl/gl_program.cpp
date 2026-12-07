#include "gl_program.h"

namespace lemon
{
    gl_program::gl_program(std::shared_ptr<context> in_context,
        std::string src_vert,
        std::string src_frag) : shader_program(in_context)
    {
        in_context->perform([&]()
        {
            this->pointer = glCreateProgram();

            this->_attach(GL_VERTEX_SHADER, src_vert, "Vertex");
            this->_attach(GL_FRAGMENT_SHADER, src_frag, "Fragment");
            
            this->_link();
            this->_use();
        }, true);
    }

    gl_program::~gl_program()
    {
        // Wrapped because this destructor is implicitly noexcept and the call
        // below rethrows on the caller's thread whatever the task threw: a
        // program deletion which fails would end the process in std::terminate
        // part-way through a shutdown which is already unwinding.  The resource
        // keeps the context alive through a shared_ptr, so this worker cannot be
        // closed under it; the transport itself is the hazard
        try
        {
            in_context->perform([&]()
            {
                glDeleteProgram(this->pointer);
            }, true);
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not delete the shader program on the context "
                "thread: " + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while deleting the shader program on the context thread");
        }
    }

    void gl_program::_attach(GLenum type, std::string source, std::string name)
    {
        GLuint shader = glCreateShader(type);

        const char *glsl = source.c_str();
        const int glsl_length = (int)source.length();

        glShaderSource(shader, 1, &glsl, &glsl_length);
        glCompileShader(shader);

        log.debug("Checking shader for compilation or syntax errors");

        GLint max_length;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &max_length);

        if (max_length > 0)
        {
            std::vector<GLchar> error_log(max_length);
            glGetShaderInfoLog(shader, max_length, &max_length, &error_log[0]);

            log.error("SHADER COMPILE ERROR:\n" + (std::string)error_log.data() + "\n");
        } else
            log.info("Shader compiled with no error messages");

        glAttachShader(pointer, shader);
        glDeleteShader(shader);
    }

    void gl_program::_link()
    {
        glLinkProgram(this->pointer);

        // Drivers do not report link failures on their own; without this
        // check a failed link only shows up later as "uniform does not
        // exist" warnings from every uniform lookup on the program
        GLint success;
        glGetProgramiv(this->pointer, GL_LINK_STATUS, &success);

        if (!success)
        {
            GLint max_length;
            glGetProgramiv(this->pointer, GL_INFO_LOG_LENGTH, &max_length);

            std::vector<GLchar> info_log(max_length);
            glGetProgramInfoLog(this->pointer, max_length, &max_length, &info_log[0]);

            log.error("SHADER PROGRAM LINK ERROR:\n" + (std::string)info_log.data() + "\n");
        } else
            log.info("Shader program linked with no error messages");
    }

    void gl_program::_use()
    {
        glUseProgram(this->pointer);
    }

    void gl_program::use()
    {
        // The program name is captured by value: the task must not read
        // this program's members when it runs, only the handle, since a
        // queued task could otherwise observe a destroyed object
        auto pointer = this->pointer;
        in_context->perform([=]()
        {
            glUseProgram(pointer);
        });
    }

    void gl_program::set_float(const std::string& name, float value)
    {
        auto pointer = this->pointer;
        // Waited through completion: the miss is reported through this
        // program's logger, so the task must not outlive the program
        in_context->perform([=, this]()
        {
            GLint location = glGetUniformLocation(pointer, name.c_str());
            if (location >= 0)
                glUniform1f(location, value);
            else
                log.warn("Uniform '" + name + "' does not exist in this program");
        }, true);
    }
}