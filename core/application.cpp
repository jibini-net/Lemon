#include "application.h"

#include <time.h>
#include <chrono>
#include <math.h>

// Define shortened names for convenience
typedef std::chrono::high_resolution_clock high_res;
typedef std::chrono::seconds sec;
typedef std::chrono::nanoseconds nano;

// Warning threshold for abnormal standard deviation
#define STD_DEV_WARNING 17.0
// Macros for calculating delta times between moments
#define delta_sec(e, s) std::chrono::duration_cast<sec>(e - s).count()
#define delta_nano(e, s) std::chrono::duration_cast<nano>(e - s).count()

namespace lemon
{
    // The application-owned worker thread which manages the parked main
    // thread.  Nothing references the main thread once the last application
    // runtime has terminated (all windowing teardown is serviced by the
    // parked main thread itself before it is released), so the static
    // destruction order of this instance relative to other globals in the
    // process is not observable.  The main thread is released by an RAII
    // guard in start(), so applications which fail with an exception still
    // release it and the process can exit instead of deadlocking.  Returning
    // from park() closes the worker and drains the tasks it captured, so a
    // request which races the release is logged and refused rather than left
    // waiting on a queue nothing will ever run
    worker_thread application::main_thread(false);

    void application::start()
    {
        // The active-application bookkeeping and main-thread release must run
        // even if context creation, setup, the frame loop, or teardown throws;
        // otherwise the parked main thread is never released and the whole
        // process deadlocks with a zombie application.  Releasing it closes the
        // worker, so any windowing request which still races in afterwards is
        // logged and refused on the caller's thread rather than stranded, and
        // nothing here may throw: the guard runs while start() is unwinding
        struct app_exit_guard
        {
            std::atomic<int>& count;
            worker_thread& main_thread;

            ~app_exit_guard()
            {
                if (count.fetch_sub(1) == 1)
                {
                    static logger log("Application");
                    log.debug("Last active application has closed; "
                        "releasing main thread");
                    main_thread.unpark();
                }
            }
        } exit_guard { active_applications, main_thread };

        try
        {
            this->app_context = ext->create_context();
            this->setup();

            // Frame counting states
            auto last_update = high_res::now();
            int frame_count = 0;
            int update_time = 5;

            // Frame-time and min/max states
            auto last_time = last_update;
            double max = -1.0, min = -1.0;
            double delta = 0.0;

            // Standard deviation states
            double mean = 0.0, mean2 = 0.0;
            double variance = 0.0;

            while (this->app_context->is_alive())
            {
                try
                {
                    // Run each frame
                    this->update(delta);
                } catch(const std::exception& ex)
                {
                    auto error = ex.what();
                    log.error(error);
                } catch(...)
                {
                    // A non-standard exception from the user update must
                    // not unwind out of the loop here: the outer catch
                    // would skip destroy(), orphaning threads still using
                    // application members
                    log.error("Application update threw a non-standard exception");
                }

                try
                {
                    this->app_context->update();
                } catch(const std::exception& ex)
                {
                    // A failed context frame must reach destroy() through a
                    // normal loop exit, not the outer catch, which skips it;
                    // closing the context lets the loop wind down in order
                    auto error = ex.what();
                    log.error("Context update failed: " + std::string(error));
                    this->app_context->kill();
                }

                {   /* FRAME COUNTING */
                    frame_count++;
                    auto time = high_res::now();

                    // Calculate frame time (nano) and frames per second.
                    // long long: a count of nanoseconds only fits in int for
                    // deltas up to ~2.1s, and a longer hitch (a stall during
                    // a resize, a breakpoint) would otherwise wrap negative
                    long long frame_time = delta_nano(time, last_time);
                    double frames = 1000000000.0 / frame_time;
                    delta = (double)frame_time / 1000000000.0;
                    // Compare to current min/max values
                    if (frames > max || max == -1.0)
                        max = frames;
                    if (frames < min || min == -1.0)
                        min = frames;
                    // Update last time for next iteration
                    last_time = time;

                    /* STANDARD DEVIATION */
                    double diff = frames - mean;
                    mean += diff / frame_count;
                    mean2 += diff * (frames - mean);
                    variance = mean2 / frame_count;

                    /* LOG OUTPUT */
                    if (delta_sec(time, last_update) >= update_time)
                    {
                        // Calculate average framerate over update period
                        float rate = (float)frame_count / update_time;
                        double percent_dev = sqrt(variance) / rate * 100;

                        // Log colorful performance stats
                        this->log.debug(std::to_string((int)rate) + " +/- "
                            + std::to_string(percent_dev) + "% fps"
                            + " (\033[1;31m" + std::to_string((int)min) + "\033[0;37m"
                            + ", \033[1;32m" + std::to_string((int)max) + "\033[0;37m"
                            + ")");
                        // Print warning if abnormally varied
                        if (percent_dev >= STD_DEV_WARNING)
                            this->log.warn("Abnormal variation in frametimes detected; "
                                 + std::to_string(percent_dev)
                                 + "% is above the warning threshold");

                        // Reset timer for period
                        last_update = time;
                        // Reset states for next period
                        frame_count = 0;
                        max = min = -1.0f;
                        mean = mean2 = variance = 0.0;
                    }
                }
            }

            this->log.debug("App context has died on current thread");
            this->destroy();
            this->app_context.reset();
        } catch(const std::exception& ex)
        {
            auto error = std::string(ex.what());
            log.error(error);
        } catch(...)
        {
            log.error("Application threw a non-standard exception");
        }

        // The exit_guard above performs this same bookkeeping as start()
        // unwinds, whether it returns normally or via an exception
    }

    application::application(std::shared_ptr<extension> ext)
    {
        this->ext = ext;
        this->active_applications.fetch_add(1);

        // Start the application on the dedicated thread
        log.debug("Starting application on dedicated thread");
        this->app_thread.execute([=, this]()
        {
            log.debug("Active on dedicated thread; looping until context dies");
            this->start();
        });
    }

    application::~application()
    { }
}
