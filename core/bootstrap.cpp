#include "bootstrap.h"

#ifdef LEMON_USE_VULKAN
#include "ext_vulkan/ext_vulkan.h"
#else
#include "ext_opengl/ext_opengl.h"
#endif
#include "ext_glfw/ext_glfw.h"

#include <future>
#include <iostream>
#include <thread>
#include <cstdlib>
#include <math.h>

#include "application.h"
#include "logger.h"
#include "worker_thread.h"
#include "resource.h"
#include "static_mesh.h"

#ifdef LEMON_USE_VULKAN
#define EXT std::shared_ptr<extension>(new ext_vulkan())
#else
#define EXT std::shared_ptr<extension>(new ext_opengl(4, 6, true, true))
#endif

namespace lemon
{
    // Define bootstrapped primary worker pool.  The main thread worker is
    // owned and defined by the application class; the main thread parks
    // inside it and is released by the application once the last active
    // application instance terminates
    worker_pool primary_pool;

    std::mutex blocks_mut;

    class bootstrap : public application
    {
        private:
            std::shared_ptr<shader_program> shader;
            std::shared_ptr<shader_buffer> bodies;
            std::vector<std::shared_ptr<shader_buffer>> blocks;

            std::future<void> obj_loader_future;
            std::shared_ptr<std::promise<void>> obj_loader_promise;

        public:
            bootstrap() : application(EXT)
            { }

            void setup()
            {
                // Load basic shader program GLSL sources
                auto src_vert = read_file("shaders/default.vert");
                auto src_frag = read_file("shaders/default.frag");
                shader = ext->create_program(app_context, src_vert, src_frag);

                // Bind a default vertex array (required on OpenGL; Vulkan
                // has no vertex array state under vertex pulling)
                #ifndef LEMON_USE_VULKAN
                app_context->perform([]()
                {
                    GLuint vertex_array;
                    glGenVertexArrays(1, &vertex_array);
                    glBindVertexArray(vertex_array);
                });
                #endif

                bodies = ext->create_buffer(app_context, 1);
                {
                    body_data data;
                    bodies->put(&data, sizeof(body_data));
                }
                bodies->map_scoped<body_data>(true, true, [&](auto mapped)
                {
                    auto w = 70.0f * 1.5f;
                    auto h = 45.0f * 1.5f;

                    mapped->num_bodies = 1;
                    mapped->bodies[0] =
                    {
                        // .transform = mat::ortho(-w, w, -h, h, -512.0f, 512.0f),
                        .transform = mat::perspective(14.0f / 9.0f, 3.14f / 2.0f, 0.1f, 512.0f),
                        .diffuse =  { 0.9f, 0.7f, 0.4f, 1.0f },

                        .diff = { 0.3f },
                        .spec = { 1.5f },
                        .spec_power = { 20.0f },
                        .ambient = { 0.14f }
                    };
                });

                obj_loader_promise = std::make_shared<std::promise<void>>();
                obj_loader_future = obj_loader_promise->get_future();

                primary_pool.execute([&]()
                {
                    auto ext = this->ext;
                    auto ctx = this->app_context;
                    auto p = this->obj_loader_promise;
                    auto blocks = &this->blocks;

                    // Any throw below (missing or corrupt model file,
                    // allocation failure during the heuristic reserve, ...)
                    // must still fulfill the promise, or destroy() waits
                    // forever on a promise that can never be fulfilled
                    try
                    {
                        std::string fname = "models/xyzrgb_dragon.obj";
                        const float heuristic = 0.03575f * 1.25f;

                        {
                            std::lock_guard<std::mutex> lock(blocks_mut);
                            blocks->clear();
                        }

                        static logger log("OBJ Loader");

                        // Slurp the whole model into one contiguous buffer; the
                        // parser below scans this buffer in place, avoiding the
                        // per-line allocations, tokenization, and callback
                        // overhead of streaming line-by-line
                        const std::string model = read_file_binary(fname);

                        std::vector<vec3> vertices;
                        vertices.reserve((size_t)(model.size() * heuristic));
                        std::vector<vec3> vertex_normals;
                        vertex_normals.reserve((size_t)(model.size() * heuristic));

                        log.debug("Reserving heuristic buffer of "
                            + std::to_string(vertices.capacity())
                            + " vertices");

                        auto current = std::make_unique<render_data>();
                        int i = 0;

                        const char* scan = model.data();
                        const char* end = scan + model.size();

                        auto is_digit = [](char c) { return c >= '0' && c <= '9'; };

                        // Advances past any contiguous run of spaces and tabs
                        auto skip_spaces = [&]()
                        {
                            while (scan < end && (*scan == ' ' || *scan == '\t' || *scan == '\r'))
                                scan++;
                        };

                        // Parses one coordinate value; strtof skips any leading
                        // whitespace before consuming the numeric literal
                        auto parse_coord = [&](float& out)
                        {
                            char* term;
                            out = strtof(scan, &term);
                            scan = term;
                        };

                        // Parses a single face-vertex reference ("v", "v/vt",
                        // "v//vn", or "v/vt/vn"); negative indices are relative
                        // to the end of the coordinate arrays
                        auto parse_ref = [&](int& pos_index, int& norm_index) -> bool
                        {
                            char* term;
                            long v = strtol(scan, &term, 10);
                            if (term == scan)
                                return false;
                            scan = term;

                            // Reject references out of range for the position
                            // array: a negative index below -(size) or a value
                            // which does not fit an int (such as LONG_MAX from
                            // strtol saturation) would wrap through the unsigned
                            // arithmetic below into a valid-looking, incorrect
                            // index
                            if (v > (long)vertices.size() || v < -(long)vertices.size())
                                return false;
                            pos_index = v < 0 ? (int)(vertices.size() + v) : (int)(v - 1);

                            if (scan < end && *scan == '/')
                            {
                                scan++;

                                // Skip the texture coordinate index, if present
                                if (scan < end && (*scan == '-' || is_digit(*scan)))
                                {
                                    strtol(scan, &term, 10);
                                    scan = term;
                                }

                                if (scan < end && *scan == '/')
                                {
                                    scan++;

                                    long n = strtol(scan, &term, 10);
                                    if (term != scan)
                                    {
                                        scan = term;

                                        // Same range guard as the position index;
                                        // an invalid normal simply falls back to
                                        // the "no normal provided" value
                                        if (n > (long)vertex_normals.size() || n < -(long)vertex_normals.size())
                                            norm_index = -1;
                                        else
                                            norm_index = n < 0
                                                ? (int)(vertex_normals.size() + n)
                                                : (int)(n - 1);
                                    }
                                }
                            }

                            return true;
                        };

                        // Appends one vertex to the current mesh block, flushing
                        // the full block to the GPU before starting a new one
                        auto emit_vertex = [&](int pos_index, int norm_index)
                        {
                            if (i == MESH_BLOCK_SIZE)
                            {
                                log.debug("Allocating next mesh block of "
                                    + std::to_string(MESH_BLOCK_SIZE)
                                    + " vertices");

                                {
                                    std::lock_guard<std::mutex> lock(blocks_mut);
                                    blocks->push_back(ext->create_buffer(ctx, 0));
                                    blocks->back()->put(current.get(), sizeof(render_data));
                                }

                                current = std::make_unique<render_data>();

                                i = 0;
                            }

                            vec3 vert = (pos_index >= 0 && (size_t)pos_index < vertices.size())
                                ? vertices[pos_index] : vec3 { 0.0f, 0.0f, 0.0f };
                            vec3 norm = (norm_index >= 0 && (size_t)norm_index < vertex_normals.size())
                                ? vertex_normals[norm_index] : vec3 { 0.0f, 0.0f, 0.0f };

                            current->vertices[i++] =
                            {
                                .position = { vert.x, vert.y, vert.z, 1.0f },
                                .diffuse = { 1.0f, 1.0f, 1.0f, 1.0f },
                                .normal_vector = { norm.x,  norm.y,  norm.z },
                                .texture_coord = { 0.0f,  1.0f },
                                .body_index = 0U
                            };
                        };

                        while (true)
                        {
                            while (scan < end &&
                                (*scan == '\n' || *scan == ' ' || *scan == '\t' || *scan == '\r'))
                                scan++;
                            if (scan >= end)
                                break;

                            char directive = *scan++;

                            if (directive == 'v')
                            {
                                char next = (scan < end) ? *scan : '\n';

                                if (next == ' ' || next == '\t' ||
                                    next == '\r' || next == '\n')
                                {
                                    vec3 position;
                                    parse_coord(position.x);
                                    parse_coord(position.y);
                                    parse_coord(position.z);
                                    vertices.push_back(position);
                                }
                                else if (next == 'n')
                                {
                                    scan++;

                                    vec3 normal;
                                    parse_coord(normal.x);
                                    parse_coord(normal.y);
                                    parse_coord(normal.z);
                                    vertex_normals.push_back(normal);
                                }
                                else
                                    // "vt" or otherwise unsupported 'v' record
                                    while (scan < end && *scan != '\n')
                                        scan++;
                            }
                            else if (directive == 'f')
                            {
                                // Fan-triangulate the face: the first vertex is
                                // shared by each emitted (first, prev, current)
                                // triangle, so polygons larger than three
                                // vertices are handled correctly as well
                                int first_pos = 0, first_norm = -1;
                                int prev_pos = 0, prev_norm = -1;

                                skip_spaces();

                                int count;
                                for (count = 0; scan < end && (*scan == '-' || is_digit(*scan)); count++)
                                {
                                    int pos_index, norm_index = -1;
                                    if (!parse_ref(pos_index, norm_index))
                                        break;

                                    if (count >= 2)
                                    {
                                        emit_vertex(first_pos, first_norm);
                                        emit_vertex(prev_pos, prev_norm);
                                        emit_vertex(pos_index, norm_index);
                                    }

                                    if (count == 0)
                                    {
                                        first_pos = pos_index;
                                        first_norm = norm_index;
                                    }

                                    prev_pos = pos_index;
                                    prev_norm = norm_index;

                                    skip_spaces();
                                }
                            }
                            else
                                // Comment or unsupported record ('vt', 'g', 's',
                                // 'l', 'mtllib', ...) — skip the rest of the line
                                while (scan < end && *scan != '\n')
                                    scan++;
                        }

                        size_t num_blocks;
                        {
                            std::lock_guard<std::mutex> lock(blocks_mut);
                            num_blocks = blocks->size();
                        }

                        // Every block pushed so far was flushed at a full
                        // boundary; the in-progress block holds the remainder
                        size_t total_vertices = num_blocks * MESH_BLOCK_SIZE + i;

                        log.info("Mesh loaded with "
                            + std::to_string(total_vertices)
                            + " vertices ("
                            + std::to_string(num_blocks)
                            + " allocated blocks)");

                        // i > 0 protects against pushing an unfilled block
                        // holding zero vertices when the model was empty
                        if (i > 0)
                        {
                            current->num_vertices = i;

                            {
                                std::lock_guard<std::mutex> lock(blocks_mut);
                                blocks->push_back(ext->create_buffer(ctx, 0));
                                blocks->back()->put(current.get(), sizeof(render_data));
                            }
                        }

                        p->set_value();
                    } catch(...)
                    {
                        p->set_exception(std::current_exception());
                    }
                });

            }

            void update(double delta)
            {
                // Activate the pipeline and supply frame state; viewport,
                // clear color, and depth state are owned by the context
                shader->use();
                shader->set_float("time", (float)glfwGetTime());

                // Render each model mesh block; not yet abstracted
                {
                    std::lock_guard<std::mutex> lock(blocks_mut);
                    for (int i = 0; i < (int)blocks.size(); i++)
                    {
                        blocks[i]->bind_base();
                        bodies->bind_base();

                        app_context->draw(MESH_BLOCK_SIZE);
                    }
                }
            }

            void destroy()
            {
                // Wait for the loader to finish; get() rethrows any exception
                // the loader captured (such as a missing model file).  A
                // failed mesh load must not prevent an orderly shutdown, so
                // log the failure and continue tearing down
                if (obj_loader_future.valid())
                {
                    try
                    {
                        obj_loader_future.get();
                    } catch(const std::exception& ex)
                    {
                        static logger log("OBJ Loader");
                        log.error("Model loading failed: " + std::string(ex.what()));
                    } catch(...)
                    {
                        static logger log("OBJ Loader");
                        log.error("Model loading failed with a non-standard exception");
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(blocks_mut);
                    this->blocks.clear();
                }

                this->bodies.reset();
                this->shader.reset();
            }
    };
}

/**
 * This application entrypoint parks the main thread for context- and windowing-
 * related tasks. The main thread will be parked by a worker thread which will
 * accept any operations which must be run on the main thread for thread-safety
 * reasons. This may include GLFW polling and other context-related operations.
 * 
 * It also spawns a collection of worker threads for arbitrary tasks. The number
 * of threads created is subject to change. These threads are global and may be
 * used by multiple contexts; they are not specific to any single context.
 * 
 * @brief Bootstraps the runtime in preparation for application operations.
 */
int main()
{
    static lemon::logger log("(Bootstrap)");

    log.info("\033[1;33m===============================================================");
    log.info("                 \033[1;31mLemon\033[0m created by \033[1;31mZach Goethel");
    log.info("\033[1;33m===============================================================");

    lemon::application::main_thread.execute([]()
    {
        try
        {
            static lemon::bootstrap app;
        } catch(const std::exception& ex)
        {
            // The guard which normally releases the parked main thread lives
            // inside application::start(); if bootstrapping the application
            // never reached (or never left) that loop, nothing else will
            // release it and the process would hang here forever
            auto error = ex.what();
            log.error("Application failed to start: " + std::string(error));
            // The release may already have run while a partially started
            // application unwound; a closed worker needs no second one
            if (!lemon::application::main_thread.is_closed())
                lemon::application::main_thread.unpark();
        } catch(...)
        {
            log.error("Application failed to start with a non-standard exception");
            if (!lemon::application::main_thread.is_closed())
                lemon::application::main_thread.unpark();
        }
    });

    lemon::application::main_thread.park();
}
