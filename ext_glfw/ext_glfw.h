#pragma once

#include "GLFW/glfw3.h"

#include <exception>

#include "core/context.h"
#include "core/logger.h"
#include "core/application.h"

namespace lemon
{
    /**
     * @brief GLFW windowing context extension implementation.
     * @author Zach Goethel
     */
    class glfw_context : public context
    {
        private:
            logger log { "GLFW Context" };
        
        public:
            /**
             * The number of contexts maintained by GLFW or requiring GLFW to be
             * active.  Upon creation of a context, this value will increment.
             * Upon destruction of a context, this value will decrement.
             * 
             * If this value is zero, construction of GLFW will initialize the
             * library.  It will not be terminated until this counter is zero.
             * 
             * @brief Tracks the number of contexts managed under GLFW.
             */
            static std::atomic<int> context_count;

            /**
             * Registers a callback which the GLFW poll loop runs on the main
             * thread immediately after glfwPollEvents pumps window-system
             * events.  Window state which the pump updates - the close
             * request, for example - must be observed from here rather than
             * from a context thread: GLFW window state may only be touched
             * on the main thread, and reading it from another thread races
             * the pump's writes.
             *
             * @brief Registers a main-thread post-pump callback.
             * @param poll Callback to run after each event pump.
             * @return A key which identifies this registration for removal.
             */
            static int add_close_poll(std::function<void()> poll);

            /**
             * Removes a registration reported by add_close_poll().  The
             * callback never runs again once this returns.
             *
             * @brief Removes a post-pump callback from the poll loop.
             * @param key The key reported when the callback was registered.
             */
            static void remove_close_poll(int key);

            /**
             * @brief Constructs a new GLFW context object.
             */
            glfw_context();

            /**
             * @brief Destroys the GLFW context object.
             */
            ~glfw_context();
    };
}