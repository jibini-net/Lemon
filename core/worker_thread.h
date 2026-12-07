#pragma once

#include <atomic>
#include <condition_variable>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "logger.h"
#include "deque.h"

namespace lemon
{
    /**
     * Thrown by execute_wait when its task is refused because the target
     * worker thread has already closed and can never service the queue again.
     * Without this the caller would wait forever on a promise which no thread
     * can fulfill, which is how the shutdown deadlock at process exit
     * presented itself.
     *
     * @brief Signals that a worker thread no longer accepts tasks.
     * @author Zach Goethel
     */
    class worker_closed : public std::runtime_error
    {
    public:
        worker_closed()
            : std::runtime_error("Worker thread has closed and no longer accepts tasks")
        { }
    };

    /**
     * Infinitely sits on a thread and executes a queue of tasks on that thread.
     * This allows multiple threads to queue tasks for execution on a collection
     * of worker threads, or for secondary threads to post tasks for execution
     * on the main thread (or a thread containing a graphical context).
     *
     * Queued execution on the main thread is useful for GLFW windowing
     * operations, as many GLFW operations may only be called from the main
     * application thread.  Execution may also be queued in a thread which
     * maintains an OpenGL or OpenAL context.  Any thread can then enqueue
     * render and audio calls.
     *
     * A worker thread can either be parked on an existing thread, or passed a
     * flag to start a new thread.  If the thread start flag is set, a new
     * thread will be spawned upon construction of a new worker thread.
     *
     * @brief Parks a thread and allows queuing of tasks for execution.
     * @author Zach Goethel
     */
    class worker_thread
    {
    private:
        /**
         * Locally maintained queue of functions which should be executed.
         * Execution is performed in a first-in first-out (FIFO) fashion. This
         * queue implementation may not be thread-safe, so access should be
         * synchronized by this worker thread container.
         *
         * The entirety of this queue will be executed upon an update cycle of
         * the worker thread.  When this queue is empty, the worker thread has
         * no tasks and will remain idle.
         *
         * @brief Task queue for this worker thread.
         */
        deque<std::shared_ptr<std::function<void()>>> execution_queue;

        /**
         * @brief Stores which thread on which this worker is operating.
         */
        std::atomic<std::thread::id> thread_id;

        /**
         * Indicates whether this worker thread is running on a parked thread.
         * A worker thread may not be parked on two threads, as that may cause
         * unexpected or undefined behavior with two threads pulling from the
         * task queue.
         *
         * @brief Set to true when this worker thread has a parked thread.
         */
        std::atomic<bool> is_parked { false };

        /**
         * Set by the destructor to request that the parked thread stop.  This
         * flag is never written by park() itself, so a stop request published
         * before the spawned thread even began executing park() can neither be
         * missed nor cancelled by park()'s re-arming of is_parked.  Written
         * and read while holding wake_mutex so the request is always visible
         * to a waiter which has not yet registered.
         */
        std::atomic<bool> stopping { false };

        /**
         * Published by park() at the very instant it decides to leave its
         * service loop, while still holding wake_mutex, and by ~worker_thread
         * alongside its stop request.  A closed worker never accepts another
         * request: execute() logs and drops it, execute_wait() logs and
         * throws, so a caller learns that shutdown happened rather than
         * waiting on a queue which will never be serviced again.
         *
         * Publishing under the same lock as the queue-empty check which ends
         * park() is what makes this a defined exit: the set of tasks the
         * closing drain must serve is fixed at that instant, because a caller
         * which was blocked acquiring this lock either had already enqueued
         * (the drain serves it) or is refused once it acquires the lock.
         * Without it, park() races late enqueues forever and the parked
         * caller deadlocks against whoever is waiting on them.
         *
         * @brief Set once this worker has stopped accepting tasks.
         */
        std::atomic<bool> closed { false };

        /**
         * Synchronization object used to wake the parked thread when tasks are
         * queued or the park is released.  Waiting while holding the associated
         * mutex guarantees that no enqueued task can ever be missed.
         */
        std::mutex wake_mutex;
        std::condition_variable wake_cv;

        /**
         * @brief The spawned thread, if create_thread was true.
         */
        std::thread thread_handle;

        /**
         * @brief Whether this worker_thread spawned its own thread.
         */
        bool owns_thread = false;

        /**
         * @brief A logger instance for log messages related to this class.
         */
        logger log { "Worker Thread" };

        bool execute_impl(std::shared_ptr<std::function<void()>> task);

        void execute_wait_impl(std::shared_ptr<std::function<void()>> task);

        /**
         * Executes every task still in the queue, taking each one under
         * wake_mutex but running it outside the lock, and barriers task
         * exceptions so a throwing task cannot unwind into the park loop or
         * out of a destructor.
         *
         * Only valid once this worker is closed.  A drain run while requests
         * are still accepted has no defined end (callers can keep enqueueing),
         * which is why park() publishes the close before draining and
         * ~worker_thread only drains after joining its worker.
         *
         * @brief Runs out the remaining tasks on this worker's queue.
         */
        void drain_queue();

    public:
        /**
         * Creates a new worker thread.  A worker thread can either park on an
         * existing thread, or spawn a new thread on which to perform task
         * execution.  See the class documentation for more information on the
         * behavior when this flag is set.
         *
         * Set the flag to false for context threads which are already running.
         * If a context is current in an existing thread, manually park a
         * worker thread on the context thread.
         *
         * Set the flag to true for threads which are simply for multithreaded
         * task execution, or if a context will be created after the worker
         * thread is started.  The created thread will automatically be parked,
         * so no manual call to the parking method is required.
         *
         * @brief Constructs and starts a new worker thread object.
         * @param create_thread Whether the worker thread should spawn a new
         *      thread on which to perform task execution.
         */
        worker_thread(bool create_thread = true);

        /**
         * @brief Shuts down the worker thread, signaling it to stop.
         */
        ~worker_thread();

        /**
         * This function will infinitely hang and execute queued tasks as they
         * are added.  The task queue will be repeatedly executed fully, such
         * that each iteration over the queue leaves the queue empty.
         *
         * When the queue is empty, this function will wait until a new task is
         * added.  The thread will then unblock to execute the task.
         *
         * This function returns once unpark() has been called and all already-
         * queued tasks have been serviced.  Returning from park() also closes
         * the worker: it never accepts another task, so a later execute() is
         * logged and dropped and a later execute_wait() throws worker_closed
         * instead of hanging.  Tasks which were already queued when the park
         * loop decided to exit are drained on this thread before it returns,
         * preserving the rule that queued work runs on the thread which owns
         * the context.
         *
         * @brief Function which sits and waits on the worker thread.
         */
        void park();

        /**
         * Signals a parked thread to stop parking and return from the park
         * function once it has finished servicing any already-queued tasks.
         * This is safe to call from any thread, whether or not the worker
         * thread created the parked thread itself.
         *
         * Calling this with no parked thread to release (before the worker
         * has parked, twice for a single park, or after the worker closed)
         * is misuse: the request is logged and ignored.  Silently clearing
         * the state instead would swallow the request, since park() re-arms
         * its flag before waiting: a park which was expecting this release
         * would then hang forever.
         *
         * @brief Releases a parked thread so that park() will return.
         */
        void unpark();

        /**
         * Reports whether this worker has stopped accepting tasks.  Callers
         * which repeatedly queue work to this worker (such as the windowing
         * poll loop) can use this to stop looping once the worker has been
         * released, instead of racing its shutdown.
         *
         * @brief Whether this worker still accepts tasks.
         * @return true If this worker has closed and services no more tasks.
         */
        bool is_closed() const;

        /**
         * Adds the provided function to the worker thread's execution queue.
         * The task will be executed at the next iteration over the task queue.
         * Execution is performed in a first-in first-out (FIFO) fashion.
         *
         * The internal queue implementation may not be thread-safe, so access
         * to it must be synchronized during adding and execution.
         *
         * Once this worker has closed, the task is logged and dropped instead
         * of queued, because no thread will ever execute it again.
         *
         * @brief Enqueues the task to execute on this worker thread.
         * @param task Function containing the task to queue for execution.
         */
        template <typename F>
        void execute(F&& task)
        {
            auto f = std::make_shared<std::function<void()>>(std::forward<F>(task));
            this->execute_impl(f);
        }

        /**
         * @brief Performs execution and hangs until the task is complete.
         * @param task Function containing the task to queue for execution.
         * @throws Any exception thrown by the task is captured on the worker
         *      thread and rethrown here once the task has completed.
         * @throws worker_closed If this worker has closed, since no thread is
         *      left to run the task and fulfill the wait.  A task which is
         *      already queued when the close is published is still serviced by
         *      the closing drain, so only requests which arrive after that
         *      point are refused.
         */
        template <typename F>
        void execute_wait(F&& task)
        {
            auto f = std::make_shared<std::function<void()>>(std::forward<F>(task));
            execute_wait_impl(f);
        }
    };

    /**
     * Represents a load-balanced collection of several worker threads.  A set
     * of worker threads will be created an managed, resulting in a unified
     * interface which will automatically execute provided tasks in the most
     * efficient manner.
     *
     * The default number of threads is the hardware concurrency value, likely
     * the number of logical processors of the host system.
     *
     * The specific implementation of load-balancing is undefined, but expect a
     * distribution of tasks to worker threads via a round-robbin selection or
     * via finding the current shortest queue.  Once an adequate workload is
     * assigned relatively evenly across worker threads, execution should remain
     * faster than single-threading despite lackluster load-balancing.
     *
     * @brief A collection of several load-balanced worker threads.
     * @author Zach Goethel
     */
    class worker_pool
    {
    private:
        /**
         * @brief Worker threads managed by this pool.
         */
        std::vector<std::unique_ptr<worker_thread>> workers;

        /**
         * @brief Atomic counter for round-robin load balancing across workers.
         */
        std::atomic<unsigned> round_robin;

        /**
         * Published by ~worker_pool, under pool_mutex, before it starts
         * releasing its workers.  execute() checks it under a shared hold of
         * that same mutex and stays holding the hold until the task is queued,
         * so a caller racing the teardown either completes its dispatch on a
         * fully intact workers vector or gets refused with worker_closed; it
         * can never read or index a vector being emptied (or take a modulo
         * by zero once empty).
         *
         * @brief Set once this pool has stopped accepting tasks.
         */
        std::atomic<bool> closed { false };

        /**
         * Guards the workers vector against the destructor's teardown.
         * execute() keeps a shared hold across the closed check and the
         * dispatch; ~worker_pool takes the exclusive hold to publish the
         * close and move the vector out, then releases the workers with the
         * lock dropped so draining tasks may still call (and be refused by)
         * execute() without deadlocking the join.
         *
         * @brief Synchronizes task dispatch against pool teardown.
         */
        std::shared_mutex pool_mutex;

        /**
         * @brief A logger instance for log messages related to this class.
         */
        logger log { "Worker Pool" };

    public:
        /**
         * Upon construction of a worker thread pool, several worker threads
         * will be created and started.  The number of threads is reliant on the
         * user's request, but when no number is provided, the number of threads
         * will match the number of logical cores on the host system.
         *
         * The constructor will block until all threads are successfully
         * started, and tasks can be assigned immediately following construction.
         *
         * @brief Constructs and starts a new pool of worker threads.
         * @param num_workers The number of threads to start and assign to this
         *      pool, which defaults to the system's number of logical cores.
         */
        worker_pool(int num_workers = std::thread::hardware_concurrency());

        /**
         * This destructor will cause worker threads to cease executing and
         * terminate.  The worker threads will also be destroyed as a result.
         *
         * This method will hang until all worker threads have terminated and
         * their memory has been deallocated.
         *
         * @brief Destroys and deallocates the worker thread pool.
         */
        ~worker_pool();

        /**
         * Adds the provided function to a selected worker thread's execution
         * queue.  The exact implementation of the worker selection (load-
         * balancing) is undefined and subject to change, but expect a round-
         * robin or "shortest queue" selection of a worker thread to perform
         * the provided task.
         *
         * There is no guarantee of execution order for tasks provided to this
         * method.  No two sequential tasks may necessarily be assigned to the
         * same worker's queue, thus execution order is unpredictable.
         *
         * @brief Enqueues the task to execute on a worker thread.
         * @param task Function containing the task to queue for execution.
         * @throws worker_closed If this pool has begun teardown, since no
         *      worker of this pool will service the task.
         */
        template <typename F>
        void execute(F&& task)
        {
            // The shared hold covers the closed check and the dispatch: the
            // destructor cannot publish the close or empty the vector while
            // either is in progress
            std::shared_lock<std::shared_mutex> guard(this->pool_mutex);

            if (this->closed.load())
                throw worker_closed();

            auto worker_index = this->round_robin.fetch_add(1) % (unsigned)this->workers.size();
            this->workers[worker_index]->execute(std::forward<F>(task));
        }
    };
}
