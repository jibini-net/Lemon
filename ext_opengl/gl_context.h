#pragma once

#include <atomic>

#include "GL/glew.h"
#include "GLFW/glfw3.h"

#include "ext_glfw/ext_glfw.h"

#include "core/context.h"

namespace lemon
{
    /**
     * @brief Managed OpenGL context built on GLFW windows and GLEW bindings.
     */
    class gl_context : public context
    {
    private:
        /**
         * @brief Keep at least one global GLFW context alive.
         */
        glfw_context global_glfw;

        /**
         * @brief The GLFW window associated with this context.
         */
        GLFWwindow* window_handle = nullptr;

        /**
         * @brief Registration key for this window's close-request poll,
         *      which the GLFW poll loop runs on the main thread (see
         *      glfw_context::add_close_poll).
         */
        int close_poll_key = -1;

        /**
         * @brief OpenGL-context-specific logger instance.
         */
        logger log { "OpenGL" };

        /**
         * @brief A static flag of whether this context should close.
         */
        std::atomic<bool> should_close { false };
    
    public:
        /**
         * @brief Construct a new OpenGL context with the given features.
         * 
         * @param major Major OpenGL version (e.g., 4 for OpenGL 4.3).
         * @param minor Minor OpenGL version (e.g., 3 for OpenGL 4.3).
         * @param core Whether this is a core profile (limits legacy features).
         * @param forward_compat Whether this context should be forward compat.
         */
        gl_context(int major, int minor, bool core, bool forward_compat);

        /**
         * @brief Destroy the OpenGL context and associated window/resources.
         */
        ~gl_context();

        /**
         * @brief Updates the context, swaps the framebuffer, and polls input.
         */
        void update();

        /**
         * @brief Draws vertex_count vertices with the current program/state.
         */
        void draw(unsigned int vertex_count);

        /**
         * @brief Checks whether this context is currently alive.
         * 
         * @return true If this context is still active and alive.
         * @return false If this context should be shut down.
         */
        bool is_alive();

        /**
         * @brief Marks that the context is inactive and should be shut down.
         */
        void kill();
    };
}
