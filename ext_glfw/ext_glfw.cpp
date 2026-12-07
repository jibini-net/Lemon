#include "ext_glfw.h"

#include <map>

namespace lemon
{
    // Initialize static context counter
    std::atomic<int> glfw_context::context_count(0);

    // Registry for post-pump window state observers (see add_close_poll)
    std::mutex& _close_poll_mutex()
    {
        // Deliberately leaked, like the GLFW error logger: the polling
        // loop outlives the contexts which registered and may still reach
        // the registry during static teardown, after any function-local
        // static would already be destroyed
        static std::mutex* mutex = new std::mutex();
        return *mutex;
    }

    std::map<int, std::function<void()> >& _close_poll_registry()
    {
        static std::map<int, std::function<void()> >* registry =
            new std::map<int, std::function<void()> >();
        return *registry;
    }

    int glfw_context::add_close_poll(std::function<void()> poll)
    {
        static std::atomic<int> next_key { 0 };
        auto key = next_key.fetch_add(1);

        std::lock_guard<std::mutex> lock(_close_poll_mutex());
        _close_poll_registry()[key] = std::move(poll);
        return key;
    }

    void glfw_context::remove_close_poll(int key)
    {
        std::lock_guard<std::mutex> lock(_close_poll_mutex());
        _close_poll_registry().erase(key);
    }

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
                    //
                    // A poll which fails for any reason besides the close is
                    // retried on the next iteration: ending the loop here
                    // would silently end close detection while live contexts
                    // still need it.  The failure is logged once per episode
                    // so a recurring fault cannot flood the output
                    bool poll_failure_logged = false;
                    while (context_count > 0 && !application::main_thread.is_closed())
                    {
                        try
                        {
                            application::main_thread.execute_wait([]()
                            {
                                ::glfwPollEvents();

                                // Window state which the pump updates (the
                                // close request, for example) is observed
                                // here, on the main thread which owns it and
                                // immediately after the pump which writes
                                // it, so context threads never touch GLFW
                                // window state or race these writes
                                std::lock_guard<std::mutex> lock(_close_poll_mutex());
                                for (auto& entry : _close_poll_registry())
                                {
                                    try
                                    {
                                        entry.second();
                                    } catch(...)
                                    {
                                        // A failing observer must not stop
                                        // the pump or the other observers
                                        static logger* poll_error_log = new logger("GLFW Polling");
                                        poll_error_log->error("A window state poll callback "
                                            "threw; it was skipped");
                                    }
                                }
                            });

                            if (poll_failure_logged)
                            {
                                poll_log.debug("Event polling recovered after a failure");
                                poll_failure_logged = false;
                            }
                        } catch(const worker_closed& ex)
                        {
                            auto error = ex.what();
                            poll_log.debug("Main thread has closed; "
                                "stopping event polling: " + std::string(error));
                            break;
                        } catch(const std::exception& ex)
                        {
                            if (!poll_failure_logged)
                            {
                                auto error = ex.what();
                                poll_log.error("Event polling failed: " + std::string(error) +
                                    "; close detection will retry on the next poll");
                                poll_failure_logged = true;
                            }
                        } catch(...)
                        {
                            if (!poll_failure_logged)
                            {
                                poll_log.error("Event polling failed with a non-standard "
                                    "exception; close detection will retry on the next poll");
                                poll_failure_logged = true;
                            }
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