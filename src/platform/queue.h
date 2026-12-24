#pragma once

#include <memory>

#include "engines.h"
#include "win.h"

// Kinds of work that compete for the same part of the computer.
enum class Lane : uint8_t { Image, Data, Pdf, Audio, Video, Archive, Count };
Lane lane_of(Fmt from, Fmt to);

// How many conversions of a kind go at the same time. The numbers come from docs/parallelism.md.
int lane_limit(Lane lane, int cores);

// A conversion in the queue. All its fields can be read from any thread.
struct Ticket {
    Job job;
    std::atomic<bool> stop{false};
    std::atomic<float> progress{0};
    enum State { Waiting, Running, Finished };
    std::atomic<int> state{Waiting};
    std::function<void(Ticket&, Result&)> done; // in a thread of the queue
    int priority = 0;
    ULONGLONG started = 0, took = 0; // milliseconds
};

// Threads appear with the work and go away when there is none.
class Queue {
public:
    explicit Queue(int most = 0); // 0 lets each kind use its own limit
    ~Queue();                     // forgets what waits, and waits for what runs
    // The same, but only for some time. False if something is still running.
    bool close(DWORD milliseconds);
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    // Bigger priority goes first; with the same one, in order.
    std::shared_ptr<Ticket> add(Job job, int priority, std::function<void(Ticket&, Result&)> done);
    void cancel(const std::shared_ptr<Ticket>& t); // done gets a Result with cancelled
    void wait();                                    // until the queue is empty

private:
    static DWORD WINAPI thread(void* self);
    void work();
    std::shared_ptr<Ticket> take(); // with the lock held

    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE changed_ = CONDITION_VARIABLE_INIT;
    std::vector<std::shared_ptr<Ticket>> waiting_;
    int running_[(int)Lane::Count] = {};
    int total_ = 0, threads_ = 0, idle_ = 0, cores_, most_;
    bool closing_ = false;
};
