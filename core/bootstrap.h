#pragma once

#include "worker_thread.h"

namespace lemon
{
    /**
     * @brief Global worker pool for multithreading across all system threads.
     */
    extern worker_pool primary_pool;
}