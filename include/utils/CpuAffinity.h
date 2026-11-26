#pragma once

#include <pthread.h>
#include <sched.h>

#include <vector>

namespace hft_system
{
    // Linux CPU-affinity helpers.
    // A new thread inherits its creator's affinity mask. So pinning one thread and then spawning
    // the others (what the old benchmark did) puts every thread on that one CPU. Pin each thread
    // explicitly, from inside the thread, to the CPU it should own.

    // Restrict the calling thread to exactly `cpu`. Returns false if the OS refuses (CPU offline,
    // outside the process's allowed set, ...).
    inline bool pin_current_thread_to_cpu(int cpu)
    {
        if (cpu < 0 || cpu >= CPU_SETSIZE)
        {
            return false;
        }
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
    }

    // The CPUs the calling thread is currently allowed to run on.
    inline std::vector<int> current_thread_allowed_cpus()
    {
        std::vector<int> cpus;
        cpu_set_t        set;
        CPU_ZERO(&set);
        if (pthread_getaffinity_np(pthread_self(), sizeof(set), &set) != 0)
        {
            return cpus;
        }
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        {
            if (CPU_ISSET(cpu, &set))
            {
                cpus.push_back(cpu);
            }
        }
        return cpus;
    }

}  // namespace hft_system
