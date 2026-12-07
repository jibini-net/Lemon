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

                // Close the worker in the same critical section as the stop
                // request: a request which arrives while this worker is being
                // destroyed must be refused, or the caller would queue onto (or
                // wait forever for) a thread which is on its way out
                closed.store(true);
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

            // Backstop for anything the worker's own closing drain missed
            // (such as a worker which was destroyed before it ever reached
            // park()); the worker is closed and joined, so no caller can add
            // more work while this runs
            drain_queue();
        }
    }

    void worker_thread::drain_queue()
    {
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

    void worker_thread::park()
    {
        if (this->closed.load())
        {
            // A closed worker accepts no further work, so entering the wait
            // loop here would park the calling thread forever.  Service
            // whatever the close captured and return
            drain_queue();
            return;
        }

        {
            // Arm the flag inside the same critical section under which
            // unpark() validates and releases it, so a release cannot slip
            // between the check and the arm and be refused as misuse
            std::lock_guard<std::mutex> lock(wake_mutex);

            if (is_parked.load())
                throw std::runtime_error("Cannot park a single worker thread more than once concurrently");

            is_parked.store(true);
        }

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
                {
                    // Leaving the loop must close the door in the same
                    // critical section as the queue-empty check above.  A
                    // caller blocked acquiring this lock (inside execute or
                    // execute_wait) resumes only once this lock is released,
                    // and then observes the close and is refused; a caller
                    // which had already enqueued is picked up by the drain
                    // below.  Without publishing here, a late enqueue lands on
                    // a queue nothing will ever service again, and its
                    // execute_wait caller waits forever.  For the parked main
                    // thread that is a process-exit deadlock: the caller blocks
                    // the teardown which would join it, and the queue has no
                    // other thread which may run it
                    closed.store(true);
                    break;
                }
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

        // Run out the tasks the close captured, on this thread, so queued work
        // still obeys the affinity of the thread which owns the context
        drain_queue();
    }

    void worker_thread::unpark()
    {
        // The flag flip is published while holding wake_mutex (the same lock
        // under which park() evaluates its wait predicate) so the wake-up can
        // never be lost in the window between that evaluation and the waiter
        // registering with the condition variable.  park() itself publishes the
        // close once it observes this request, so requests racing the release
        // are refused by the same lock which ends the park loop
        {
            std::lock_guard<std::mutex> lock(wake_mutex);

            if (!is_parked.load())
            {
                // Misuse: there is no parked thread to release, because
                // park() was never entered, its wait was already released,
                // or this worker has since closed.  Clearing the flag here
                // would swallow the request, since park() re-arms it before
                // waiting: a park expecting this release would then hang
                this->log.error("Method unpark() found no parked thread to "
                    "release (park() was never entered, its wait was already "
                    "released, or the worker closed); the request is ignored");
                return;
            }

            is_parked.store(false);
        }
        wake_cv.notify_all();
    }

    bool worker_thread::is_closed() const
    {
        return this->closed.load();
    }

    bool worker_thread::execute_impl(std::shared_ptr<std::function<void()>> task)
    {
        std::lock_guard<std::mutex> lock(wake_mutex);

        if (this->closed.load())
        {
            // Dropped rather than queued: nothing will ever poll this queue
            // again, so the task would sit there unnoticed forever
            this->log.warn("Task dropped; this worker thread has closed");
            return false;
        }

        this->execution_queue.add(std::move(task));
        wake_cv.notify_all();
        return true;
    }

    void worker_thread::execute_wait_impl(std::shared_ptr<std::function<void()>> task)
    {
        if (std::this_thread::get_id() == thread_id.load())
        {
            // Checked before the close: this path touches no queue and never
            // waits on another thread, so it stays valid even while the
            // closing drain is running.  Refusing it would break a task which
            // is being drained on its own worker and queues work back to it
            // (and would strand the caller on a future nothing fulfills)
            //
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

        if (!execute_impl(wrapper))
            // Refused because the worker has closed: waiting on the promise
            // would hang forever, which is exactly the shutdown deadlock this
            // replaces.  A task which was already queued when the close was
            // published is still serviced by the closing drain, so only a
            // request which arrives after that point gets this answer
            throw worker_closed();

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
        // Publish the close and move the vector out under the exclusive hold:
        // an execute() which raced the close finishes its dispatch on a fully
        // intact vector (its shared hold blocks this one), and any which
        // arrives after gets the same worker_closed signal a closed single
        // worker produces
        std::vector<std::unique_ptr<worker_thread>> retiring;
        {
            std::unique_lock<std::shared_mutex> guard(this->pool_mutex);

            this->closed.store(true);
            retiring = std::move(this->workers);
        }

        // Joined with the lock dropped: a task drained by a retiring worker
        // may still call execute(); it is refused by the published close
        // rather than deadlocking on this join
        for (auto& worker : retiring)
        {
            worker.reset();
        }
        retiring.clear();
    }
}
