#include "ext_glfw.h"

namespace lemon
{
    // Initialize static context counter
    std::atomic<int> glfw_context::context_count(0);

    glfw_context::glfw_context() : context()
    {
        static worker_thread polling(true);

        // GLFW operations must be executed on the main thread
        // Operation will hang until executed
        application::main_thread.execute_wait([&]()
        {
            // Initialize if this is the first/only context
            if (glfw_context::context_count.fetch_add(1) == 0)
            {
                // Attempt to initialize GLFW library
                if (!glfwInit())
                    throw std::runtime_error("Could not initialize GLFW windowing library");

                // Report GLFW errors (failed window or surface creation, etc.)
                // instead of swallowing them silently
                glfwSetErrorCallback([](int error, const char* description)
                {
                    // Deliberately leaked: GLFW can report errors (such as
                    // from glfwTerminate) during static teardown, after any
                    // function-local static would already be destroyed
                    static logger* glfw_log = new logger("GLFW Error");
                    glfw_log->error("GLFW error " + std::to_string(error) + ": "
                        + std::string(description));
                });

                this->log.info("Initialized global GLFW context");

                polling.execute([&]()
                {
                    // Deliberately not this->log: this task outlives the
                    // context which started it (polling is static), so the
                    // loop may still run after this glfw_context is destroyed
                    logger poll_log("GLFW Polling");

                    // The loop must observe the main thread's release as well
                    // as the context count: a nonzero count can still outlive
                    // the parked main thread during teardown, and once
                    // main_thread has closed, its queue is never serviced
                    // again, so another poll would be refused
                    while (context_count > 0 && !application::main_thread.is_closed())
                    {
                        try
                        {
                            application::main_thread.execute_wait(::glfwPollEvents);
                        } catch(const worker_closed& ex)
                        {
                            auto error = ex.what();
                            poll_log.debug("Main thread has closed; "
                                "stopping event polling: " + std::string(error));
                            break;
                        } catch(const std::exception& ex)
                        {
                            auto error = ex.what();
                            poll_log.error("Event polling failed: " + std::string(error));
                            break;
                        } catch(...)
                        {
                            poll_log.error("Event polling failed with a non-standard exception");
                            break;
                        }

                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                });
            }
        });
    }

    glfw_context::~glfw_context()
    {
        // Wrapped because a teardown which races the main thread's release is
        // refused with worker_closed, and this destructor is implicitly
        // noexcept: an exception escaping here would call std::terminate
        // instead of finishing the shutdown
        try
        {
            // GLFW operations must be executed on the main thread
            // Operation will hang until executed
            application::main_thread.execute_wait([&]()
            {
                // Terminate if this is the last/only context
                if (glfw_context::context_count.fetch_sub(1) == 1)
                {
                    this->log.info("Terminating global GLFW context");

                    // Terminate the GLFW library
                    glfwTerminate();
                }
            });
        } catch(const std::exception& ex)
        {
            auto error = ex.what();
            this->log.error("Could not terminate GLFW on the main thread: "
                + std::string(error));
        } catch(...)
        {
            this->log.error("Exception while terminating GLFW on the main thread");
        }
    }
}