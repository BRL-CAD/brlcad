/*                    T I E N E T _ S Y N C . C P P
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>

#include "bu/exit.h"

#include "tienet.h"

struct tienet_sem_state {
    explicit tienet_sem_state(int initial) : value(initial) {}

    std::mutex mutex;
    std::condition_variable condition;
    int value;
};

struct tienet_mutex_state {
    std::mutex mutex;
};

struct tienet_thread_state {
    std::thread thread;
};

template <typename T>
static T *
tienet_state(void *state, const char *name)
{
    if (!state)
	bu_bomb(name);
    return static_cast<T *>(state);
}

extern "C" void
tienet_sem_init(tienet_sem_t *sem, int value)
{
    sem->state = new (std::nothrow) tienet_sem_state(value);
    if (!sem->state)
	bu_bomb("unable to initialize ADRT semaphore");
}

extern "C" void
tienet_sem_free(tienet_sem_t *sem)
{
    delete static_cast<tienet_sem_state *>(sem->state);
    sem->state = nullptr;
}

extern "C" void
tienet_sem_post(tienet_sem_t *sem)
{
    auto *state = tienet_state<tienet_sem_state>(sem->state, "invalid ADRT semaphore");
    {
	std::lock_guard<std::mutex> guard(state->mutex);
	++state->value;
    }
    state->condition.notify_one();
}

extern "C" void
tienet_sem_wait(tienet_sem_t *sem)
{
    auto *state = tienet_state<tienet_sem_state>(sem->state, "invalid ADRT semaphore");
    std::unique_lock<std::mutex> lock(state->mutex);
    state->condition.wait(lock, [state]() { return state->value > 0; });
    --state->value;
}

extern "C" int
tienet_sem_trywait(tienet_sem_t *sem)
{
    auto *state = tienet_state<tienet_sem_state>(sem->state, "invalid ADRT semaphore");
    std::lock_guard<std::mutex> guard(state->mutex);
    if (!state->value)
	return 0;
    --state->value;
    return 1;
}

extern "C" int
tienet_sem_value(tienet_sem_t *sem)
{
    auto *state = tienet_state<tienet_sem_state>(sem->state, "invalid ADRT semaphore");
    std::lock_guard<std::mutex> guard(state->mutex);
    return state->value;
}

extern "C" void
tienet_mutex_init(tienet_mutex_t *mutex)
{
    mutex->state = new (std::nothrow) tienet_mutex_state;
    if (!mutex->state)
	bu_bomb("unable to initialize ADRT mutex");
}

extern "C" void
tienet_mutex_free(tienet_mutex_t *mutex)
{
    delete static_cast<tienet_mutex_state *>(mutex->state);
    mutex->state = nullptr;
}

extern "C" void
tienet_mutex_lock(tienet_mutex_t *mutex)
{
    tienet_state<tienet_mutex_state>(mutex->state, "invalid ADRT mutex")->mutex.lock();
}

extern "C" void
tienet_mutex_unlock(tienet_mutex_t *mutex)
{
    tienet_state<tienet_mutex_state>(mutex->state, "invalid ADRT mutex")->mutex.unlock();
}

extern "C" int
tienet_thread_start(tienet_thread_t *thread, tienet_thread_func_t *func, void *arg)
{
    auto *state = new (std::nothrow) tienet_thread_state;
    if (!state)
	return -1;
    try {
	state->thread = std::thread([func, arg]() { (void)func(arg); });
    } catch (...) {
	delete state;
	return -1;
    }
    thread->state = state;
    return 0;
}

extern "C" void
tienet_thread_join(tienet_thread_t *thread)
{
    auto *state = tienet_state<tienet_thread_state>(thread->state, "invalid ADRT thread");
    if (state->thread.joinable())
	state->thread.join();
    delete state;
    thread->state = nullptr;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
