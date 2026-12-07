#pragma once

namespace lemon
{
    /**
     * @brief A two-dimensional floating point vector.
     * @author Zach Goethel
     */
    struct vec2
    {
        float x, y;

        vec2 operator +(const vec2& other) const;
        vec2 operator -(const vec2& other) const;
        vec2 operator *(float scale) const;

        /**
         * @brief Performs a dot product with the provided vector.
         * @return The resulting dot product value.
         */
        float dot(const vec2& other) const;
    };
    
    /**
     * @brief A three-dimensional floating point vector.
     * @author Zach Goethel
     */
    struct vec3 : vec2
    {
        float z;

        vec3 operator +(const vec3& other) const;
        vec3 operator -(const vec3& other) const;
        vec3 operator *(float scale) const;

        /**
         * @brief Performs a cross product with the provided vector.
         * @return The resulting cross product vector.
         */
        vec3 cross(const vec3& other) const;

        /**
         * @brief Performs a dot product with the provided vector.
         * @return The resulting dot product value.
         */
        float dot(const vec3& other) const;
    };
    
    /**
     * @brief A four-dimensional floating point vector.
     * @author Zach Goethel
     */
    struct vec4 : vec3
    {
        float w;

        vec4 operator +(const vec4& other) const;
        vec4 operator -(const vec4& other) const;
        vec4 operator *(float scale) const;

        /**
         * @brief Performs a dot product with the provided vector.
         * @return The resulting dot product value.
         */
        float dot(const vec4& other) const;
    };

    /**
     * @brief A four-by-four floating point matrix.
     * @author Zach Goethel
     */
    struct mat4
    {
        float values[4][4] =
        {
            { 1.0f, 0.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f, 1.0f }
        };

        /**
         * Composes this matrix with another; the true (untransposed) product
         * is A * B, consistent with how the projection helpers and the
         * shaders order their transformations.
         */
        mat4 operator *(const mat4& other) const;

        /**
         * Transforms a column vector by this matrix (the true, untransposed
         * matrix), matching GLSL's M * vec convention.
         */
        vec4 operator *(const vec4& vec) const;
    };

    namespace mat
    {
        /**
         * @brief Creates an orthographic projection matrix.
         * @param left The left edge of the orthographic space.
         * @param right The right edge of the orthographic space.
         * @param bottom The bottom edge of the orthographic space.
         * @param top The top edge of the orthographic space.
         * @param near The near-clipping plane of the orthographic space.
         * @param far The far-clipping plane of the orthographic space.
         * @return The newly created orthographic matrix.
         */
        mat4 ortho(float left, float right, float bottom, float top, float near, float far);

        /**
         * @brief Creates a perspective projection matrix.
         * @param aspect The aspect ratio of the screen (width / height).
         * @param fov The field of view of the projection in radians.
         * @param near The near-clipping plane of the projected space.
         * @param far The far-clipping plane of the projected space.
         * @return The newly created projection matrix.
         */
        mat4 perspective(float aspect, float fov, float near, float far);
    };
}