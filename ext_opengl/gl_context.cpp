#include "gl_context.h"

namespace lemon
{
    void GLAPIENTRY _gl_message_callback(GLenum source, GLenum type, GLuint id, GLenum severity,
                    GLsizei length, const GLchar* message, const void* userParam )
    {
        std::lock_guard<std::mutex> lock(_log_mutex());
        std::cerr << message << std::endl;
    }

    gl_context::gl_context(
        int major, int minor,
        bool core,
        bool forward_compat
    ) : context()
    {
        log.info("Creating a new OpenGL context and pipelines ("
            + std::to_string(major)
            + "."
            + std::to_string(minor)
            + (core ? " core" : "")
            + ")");

        // GLFW window must be created on main thread
        application::main_thread.execute_wait([&]()
        {
            glfwDefaultWindowHints();
            // Set the context version
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, major);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, minor);
            // Set the core flag (limits legacy features)
            if (core)
                glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
            // Set the forward compatibility flag
            glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, forward_compat);
            // Enable experimental GLEW features for newer OpenGL versions
            glewExperimental = major * 10 + minor >= 33;
            glfwWindowHint(GLFW_SAMPLES, 16);

            // Create new window handle and make current
            this->window_handle = glfwCreateWindow(1400, 900, "Lemon", NULL, NULL);
            if (!this->window_handle)
                throw std::runtime_error("Could not create the GLFW window; the "
                    "requested OpenGL version or profile is unavailable on this "
                    "system (macOS provides no OpenGL newer than 4.1)");

            // The window's close request is observed on the main thread by
            // the GLFW poll loop, immediately after the pump which updates
            // it; this context's thread never queries GLFW window state
            this->close_poll_key = glfw_context::add_close_poll([this]()
            {
                if (glfwWindowShouldClose(this->window_handle))
                    this->should_close.store(true);
            });

            glfwMakeContextCurrent(this->window_handle);

            // Initialize GLEW context bindings
            if (glewInit() != GLEW_OK)
            {
                log.error("GLEW failed to initialize; check system requirements and libraries");

                glfwTerminate();
                throw std::exception();
            }

            log.debug("Successfully initialized GLEW bindings for current context");
            // Relinquish the context from the main thread
            glfwMakeContextCurrent(NULL);
        });

        // Make this context current in the dedicated worker thread
        auto window_handle = this->window_handle;
        this->perform([=]()
        {
            glfwMakeContextCurrent(window_handle);

            glEnable(GL_DEBUG_OUTPUT);
            glDebugMessageCallback(_gl_message_callback, 0);

            // Fixed drawing state; viewport and depth handling previously
            // lived in the application frame loop, and are owned by the
            // context so applications remain backend-agnostic
            glViewport(0, 0, 1400, 900);
            glClearColor(0.1f, 0.06f, 0.0f, 1.0f);

            glEnable(GL_DEPTH_TEST);
        }, true);
    }

    gl_context::~gl_context()
    {
        log.info("Destroying OpenGL context and related resources");

        // GLFW windows must be destroyed on the main thread
        auto window_handle = this->window_handle;

        // Wrapped because a teardown which races the main thread's release is
        // refused with worker_closed, and this destructor is implicitly
        // noexcept: an exception escaping here would call std::terminate
        // instead of finishing the shutdown
        try
        {
            application::main_thread.execute_wait([=, this]()
            {
                // Stop polling the window's state in the same main-thread
                // task which destroys the handle: no poll can query the
                // window after this point
                glfw_context::remove_close_poll(this->close_poll_key);
                glfwDestroyWindow(window_handle);
            });
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not destroy the GLFW window on the main thread: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while destroying the GLFW window on the main thread");
        }
    }

    void gl_context::update()
    {
        this->perform([&]()
        {
            glFlush();

            // The window's close request is raised on the main thread by
            // the GLFW poll loop, which queries the window immediately
            // after its event pump (see the constructor): GLFW window
            // state may only be touched on the main thread, and reading
            // it here would race the pump's writes.  The loop notices the
            // flag through is_alive(); the swap below still paces this
            // final frame
            glfwSwapInterval(true);
            glfwSwapBuffers(this->window_handle);

            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }, true);
    }

    void gl_context::draw(unsigned int vertex_count)
    {
        this->perform([=]()
        {
            glDrawArrays(GL_TRIANGLES, 0, vertex_count);
        });
    }

    bool gl_context::is_alive()
    {
        return !this->should_close.load();
    }

    void gl_context::kill()
    {
        this->should_close.store(true);
    }
}
