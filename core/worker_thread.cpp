#include "worker_thread.h"

#include <chrono>

#include "logger.h"

namespace lemon
{
    worker_thread::worker_thread(bool create_thread)
    {
        if (create_thread)
        {
            owns_thread = true;
            thread_handle = std::thread(&worker_thread::park, this);
        }
    }

    worker_thread::~worker_thread()
    {
        if (owns_thread)
        {
            // Execute any already-queued tasks (such as completion signals
            // for waiting callers) before releasing the parked thread so that
            // no enqueued work is silently dropped and no caller is stranded
            while (execution_queue.size() > 0)
            {
                try
                {
                    auto task = execution_queue.poll();
                    try
                    {
                        (*task)();
                    } catch(const std::exception& ex)
                    {
                        auto error = ex.what();
                        log.error(error);
                    }
                } catch(const std::exception&)
                {
                    // Still-parked worker raced us for the remaining tasks;
                    // they will be serviced before the worker observes this
                    // thread releasing the park, so nothing is lost
                    break;
                }
            }

            is_parked.store(false);
            wake_cv.notify_all();

            if (thread_handle.joinable())
                thread_handle.join();
        }
    }

    void worker_thread::park()
    {
        if (is_parked.exchange(true))
            throw std::runtime_error("Cannot park a single worker thread more than once concurrently");

        thread_id.store(std::this_thread::get_id());

        while (true)
        {
            std::shared_ptr<std::function<void()>> task = nullptr;

            {
                // Hold the lock while observing the queue so that a task
                // which is enqueued (while holding this same lock) can never
                // be missed by the wait below
                std::unique_lock<std::mutex> lock(wake_mutex);

                while (execution_queue.size() == 0 && is_parked.load())
                    wake_cv.wait(lock);

                // Service any remaining tasks (even once unparked) so that
                // no calling thread is left waiting on a dropped task
                if (execution_queue.size() > 0)
                    task = execution_queue.poll();
                else if (!is_parked.load())
                    break;
            }

            if (task != nullptr)
            {
                try
                {
                    (*task)();
                } catch(const std::exception& ex)
                {
                    auto error = ex.what();
                    log.error(error);
                }
            }
        }
    }

    void worker_thread::unpark()
    {
        is_parked.store(false);
        wake_cv.notify_all();
    }

    void worker_thread::execute_impl(std::shared_ptr<std::function<void()>> task)
    {
        std::lock_guard<std::mutex> lock(wake_mutex);
        this->execution_queue.add(std::move(task));
        wake_cv.notify_all();
    }

    void worker_thread::execute_wait_impl(std::shared_ptr<std::function<void()>> task)
    {
        if (std::this_thread::get_id() == thread_id.load())
        {
            try
            {
                (*task)();
            } catch(const std::exception& ex)
            {
                auto error = ex.what();
                log.error(error);
            }

            return;
        }

        auto done = std::make_shared<std::promise<void>>();
        auto done_signal = done->get_future();

        auto wrapper = std::make_shared<std::function<void()>>([f = std::move(task), done]() mutable
        {
            try
            {
                (*f)();
            } catch(const std::exception& ex)
            {
                auto error = std::string(ex.what());
                logger("Worker Thread").error(error);
            }
            done->set_value();
        });
        execute_impl(wrapper);

        done_signal.wait();
    }

    worker_pool::worker_pool(int num_workers)
    {
        log.debug("Starting up a thread pool with " + std::to_string(num_workers) + " members");

        this->round_robin.store(0);

        for (int i = 0; i < num_workers; i++)
            this->workers.push_back(std::make_unique<worker_thread>(true));
    }

    worker_pool::~worker_pool()
    {
        for (auto& worker : workers)
        {
            worker.reset();
        }
        workers.clear();
    }
}
