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

            // Join before draining: a worker which is mid-task does not hold
            // wake_mutex (only the park loop's poll does), so draining while
            // it still lives could execute two tasks from this queue
            // concurrently on two threads and break the single-thread
            // affinity this class exists to provide.  The parked worker
            // services already-queued tasks even while stopping and exits on
            // the request, so once join() returns the worker is gone and the
            // queue is exclusively this thread's to drain
            if (thread_handle.joinable())
                thread_handle.join();

            // Execute any tasks still in the queue (such as completion
            // signals enqueued for waiting callers after the worker's final
            // pass) so that no enqueued work is silently dropped and no
            // caller is stranded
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
            // Executed inline on the calling thread: propagate the exception
            // (after logging) so callers learn the task failed instead of
            // continuing with partially-initialized state
            try
            {
                (*task)();
            } catch(const std::exception& ex)
            {
                auto error = std::string(ex.what());
                log.error(error);
                throw;
            } catch(...)
            {
                log.error("Task threw a non-standard exception");
                throw;
            }

            return;
        }

        auto done = std::make_shared<std::promise<void>>();
        auto done_signal = done->get_future();

        auto wrapper = std::make_shared<std::function<void()>>([f = std::move(task), done]() mutable
        {
            // The executing worker must never unwind into the park loop, so
            // capture the exception and transport it to the waiting caller
            // through the promise instead of discarding it
            try
            {
                (*f)();
                done->set_value();
            } catch(...)
            {
                done->set_exception(std::current_exception());
            }
        });
        execute_impl(wrapper);

        // Blocks until the wrapper has fulfilled the promise; any exception
        // thrown by the task is rethrown here on the calling thread
        done_signal.get();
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
