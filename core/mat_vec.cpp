#include <math.h>

#include "mat_vec.h"

namespace lemon
{
    // Operator and product definitions.  Matrices are stored transposed (see
    // the note in mat::ortho), so the products below evaluate against the
    // true (untransposed) representation, matching the projection helpers,
    // GLSL's M * vec convention, and the shaders' proj * view * model order

    vec2 vec2::operator +(const vec2& other) const
    {
        vec2 result { x + other.x, y + other.y };
        return result;
    }

    vec2 vec2::operator -(const vec2& other) const
    {
        vec2 result { x - other.x, y - other.y };
        return result;
    }

    vec2 vec2::operator *(float scale) const
    {
        vec2 result { x * scale, y * scale };
        return result;
    }

    float vec2::dot(const vec2& other) const
    {
        return x * other.x + y * other.y;
    }

    vec3 vec3::operator +(const vec3& other) const
    {
        vec3 result { x + other.x, y + other.y, z + other.z };
        return result;
    }

    vec3 vec3::operator -(const vec3& other) const
    {
        vec3 result { x - other.x, y - other.y, z - other.z };
        return result;
    }

    vec3 vec3::operator *(float scale) const
    {
        vec3 result { x * scale, y * scale, z * scale };
        return result;
    }

    vec3 vec3::cross(const vec3& other) const
    {
        vec3 result
        {
            y * other.z - z * other.y,
            z * other.x - x * other.z,
            x * other.y - y * other.x
        };
        return result;
    }

    float vec3::dot(const vec3& other) const
    {
        return x * other.x + y * other.y + z * other.z;
    }

    vec4 vec4::operator +(const vec4& other) const
    {
        vec4 result { x + other.x, y + other.y, z + other.z, w + other.w };
        return result;
    }

    vec4 vec4::operator -(const vec4& other) const
    {
        vec4 result { x - other.x, y - other.y, z - other.z, w - other.w };
        return result;
    }

    vec4 vec4::operator *(float scale) const
    {
        vec4 result { x * scale, y * scale, z * scale, w * scale };
        return result;
    }

    float vec4::dot(const vec4& other) const
    {
        return x * other.x + y * other.y + z * other.z + w * other.w;
    }

    mat4 mat4::operator *(const mat4& other) const
    {
        // For stored (transposed) matrices Sa = A^T and Sb = B^T, the stored
        // form of the true product A * B is (A * B)^T = B^T * A^T: the plain
        // row-major product of the stored arrays in reverse operand order
        mat4 result;
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
            {
                float sum = 0.0f;
                for (int k = 0; k < 4; k++)
                    sum += other.values[i][k] * values[k][j];
                result.values[i][j] = sum;
            }
        return result;
    }

    vec4 mat4::operator *(const vec4& vec) const
    {
        // Multiplying storage column j by the vector's components equals the
        // true matrix M times vec, since the storage row j holds M^T's row j
        vec4 result
        {
            values[0][0] * vec.x + values[1][0] * vec.y
                + values[2][0] * vec.z + values[3][0] * vec.w,
            values[0][1] * vec.x + values[1][1] * vec.y
                + values[2][1] * vec.z + values[3][1] * vec.w,
            values[0][2] * vec.x + values[1][2] * vec.y
                + values[2][2] * vec.z + values[3][2] * vec.w,
            values[0][3] * vec.x + values[1][3] * vec.y
                + values[2][3] * vec.z + values[3][3] * vec.w
        };
        return result;
    }

    namespace mat
    {
        mat4 ortho(float left, float right, float bottom, float top, float near, float far)
        {
            return mat4
            {
                {
                    // Note: representation is transposed from reality
                    { 1.0f / ((right - left) / 2.0f), 0.0f, 0.0f, 0.0f },
                    { 0.0f, 1.0f / ((top - bottom) / 2.0f), 0.0f, 0.0f },
                    { 0.0f, 0.0f, 1.0f / ((near - far) / 2.0f), 0.0f },
                    { 0.0f, 0.0f, (near + far) / (near - far), 1.0f }
                }
            };
        }

        mat4 perspective(float aspect, float fov, float near, float far)
        {
            return mat4
            {
                {
                    // Note: representation is transposed from reality
                    { 1.0f / (aspect * (float)tan(fov / 2.0f)), 0.0f, 0.0f, 0.0f },
                    { 0.0f, 1.0f / (float)tan(fov / 2.0f), 0.0f, 0.0f },
                    { 0.0f, 0.0f, (near + far) / (near - far), -1.0f },
                    { 0.0f, 0.0f, (2.0f * far * near) / (near - far), 0.0f }
                }
            };
        }
    };
}