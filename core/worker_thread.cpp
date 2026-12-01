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
        else
        {
            // A worker parked on the current thread can identify that thread
            // immediately, so execute_wait callers need not race park()
            thread_id.store(std::this_thread::get_id());
        }
    }

    worker_thread::~worker_thread()
    {
        if (owns_thread)
        {
            // Publish the stop request while holding wake_mutex.  Either the
            // worker has already registered as a waiter (and the notification
            // below wakes it) or it has not yet evaluated the wait predicate,
            // in which case it observes this request once it acquires the
            // lock.  Because park() never writes this flag, the request also
            // cannot be cancelled if the spawned thread had not started yet
            // when the destructor began
            {
                std::lock_guard<std::mutex> lock(wake_mutex);
                is_parked.store(false);
                stopping.store(true);
            }
            wake_cv.notify_all();

            // Execute any already-queued tasks (such as completion signals
            // for waiting callers) so that no enqueued work is silently
            // dropped and no caller is stranded.  Polling is performed under
            // wake_mutex so it can never race with a still-parked worker's
            // concurrent draining of the same queue
            while (true)
            {
                std::shared_ptr<std::function<void()>> task = nullptr;
                {
                    std::lock_guard<std::mutex> lock(wake_mutex);
                    if (execution_queue.size() == 0)
                        break;
                    task = execution_queue.poll();
                }

                try
                {
                    (*task)();
                } catch(const std::exception& ex)
                {
                    auto error = ex.what();
                    log.error(error);
                } catch(...)
                {
                    log.error("Task threw a non-standard exception");
                }
            }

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
                // Hold the lock while observing the queue and the stop
                // request so that neither a task which is enqueued nor a
                // stop which is published (while holding this same lock)
                // can ever be missed by the wait below
                std::unique_lock<std::mutex> lock(wake_mutex);

                while (execution_queue.size() == 0 && is_parked.load() && !stopping.load())
                    wake_cv.wait(lock);

                // Service any remaining tasks (even once unparked) so that
                // no calling thread is left waiting on a dropped task
                if (execution_queue.size() > 0)
                    task = execution_queue.poll();
                else if (!is_parked.load() || stopping.load())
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
                } catch(...)
                {
                    log.error("Task threw a non-standard exception");
                }
            }
        }
    }

    void worker_thread::unpark()
    {
        // The flag flip is published while holding wake_mutex (the same lock
        // under which park() evaluates its wait predicate) so the wake-up can
        // never be lost in the window between that evaluation and the waiter
        // registering with the condition variable
        {
            std::lock_guard<std::mutex> lock(wake_mutex);
            is_parked.store(false);
        }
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
            } catch(...)
            {
                logger("Worker Thread").error("Task threw a non-standard exception");
            }
            done->set_value();
        });
        execute_impl(wrapper);

        done_signal.wait();
    }

    worker_pool::worker_pool(int num_workers)
    {
        // std::thread::hardware_concurrency() is permitted to report 0 when
        // the information is unavailable; the default argument and the
        // round-robin modulo both require at least one worker
        if (num_workers < 1)
            num_workers = 1;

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
