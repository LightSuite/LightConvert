#include "queue.h"

#include <algorithm>

Lane lane_of(Fmt from, Fmt to)
{
    const Family a = format_info(from).family, b = format_info(to).family;
    if (a == Family::Archive)
        return Lane::Archive;
    if (a == Family::Video || (b == Family::Video))
        return b == Family::Audio ? Lane::Audio : Lane::Video;
    if (a == Family::Audio)
        return Lane::Audio;
    if (from == Fmt::Pdf)
        return Lane::Pdf;
    return a == Family::Image ? Lane::Image : Lane::Data;
}

int lane_limit(Lane lane, int cores)
{
    // A video already uses several processors and near 1 GB of memory: from 4 on there is nothing to win.
    return lane == Lane::Video ? std::max(1, std::min(4, cores / 4)) : cores;
}

Queue::Queue(int most) : most_(most)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    cores_ = (int)si.dwNumberOfProcessors;
}

Queue::~Queue() { close(INFINITE); }

bool Queue::close(DWORD milliseconds)
{
    const ULONGLONG start = GetTickCount64();
    AcquireSRWLockExclusive(&lock_);
    closing_ = true;
    waiting_.clear();
    WakeAllConditionVariable(&changed_);
    ULONGLONG spent = 0;
    while (threads_ && (milliseconds == INFINITE || spent < milliseconds)) {
        SleepConditionVariableSRW(&changed_, &lock_, milliseconds == INFINITE ? INFINITE : (DWORD)(milliseconds - spent), 0);
        spent = GetTickCount64() - start;
    }
    const bool done = !threads_;
    ReleaseSRWLockExclusive(&lock_);
    return done;
}

std::shared_ptr<Ticket> Queue::add(Job job, int priority, std::function<void(Ticket&, Result&)> done)
{
    auto t = std::make_shared<Ticket>();
    t->job = std::move(job);
    t->priority = priority;
    t->done = std::move(done);
    Ticket* raw = t.get(); // the job lives inside the ticket
    t->job.cancel = &raw->stop;
    t->job.progress = [raw](double p) { raw->progress.store((float)p, std::memory_order_relaxed); };

    AcquireSRWLockExclusive(&lock_);
    auto at = waiting_.end();
    while (at != waiting_.begin() && (*(at - 1))->priority < priority)
        --at;
    waiting_.insert(at, t);
    if ((int)waiting_.size() > idle_ && threads_ < (most_ ? most_ : cores_)) {
        const HANDLE h = CreateThread(nullptr, 0, thread, this, 0, nullptr);
        if (h) {
            threads_++;
            CloseHandle(h);
        }
    }
    WakeConditionVariable(&changed_);
    ReleaseSRWLockExclusive(&lock_);
    return t;
}

void Queue::cancel(const std::shared_ptr<Ticket>& t)
{
    t->stop = true;
    AcquireSRWLockExclusive(&lock_);
    const auto at = std::find(waiting_.begin(), waiting_.end(), t);
    const bool waited = at != waiting_.end();
    if (waited)
        waiting_.erase(at);
    ReleaseSRWLockExclusive(&lock_);
    if (waited) {
        Result r = stopped();
        t->state = Ticket::Finished;
        t->done(*t, r);
        WakeAllConditionVariable(&changed_);
    }
}

void Queue::wait()
{
    AcquireSRWLockExclusive(&lock_);
    while (!waiting_.empty() || total_)
        SleepConditionVariableSRW(&changed_, &lock_, INFINITE, 0);
    ReleaseSRWLockExclusive(&lock_);
}

std::shared_ptr<Ticket> Queue::take()
{
    for (auto at = waiting_.begin(); at != waiting_.end(); ++at) {
        const Lane lane = lane_of((*at)->job.from, (*at)->job.to);
        if (running_[(int)lane] >= (most_ ? most_ : lane_limit(lane, cores_)))
            continue;
        std::shared_ptr<Ticket> t = *at;
        waiting_.erase(at);
        running_[(int)lane]++;
        total_++;
        return t;
    }
    return nullptr;
}

DWORD WINAPI Queue::thread(void* self)
{
    const ComThread com;
    // The window must answer even with every core busy.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    static_cast<Queue*>(self)->work();
    return 0;
}

void Queue::work()
{
    AcquireSRWLockExclusive(&lock_);
    for (;;) {
        const std::shared_ptr<Ticket> t = closing_ ? nullptr : take();
        if (!t) {
            idle_++;
            const BOOL woke = !closing_ && SleepConditionVariableSRW(&changed_, &lock_, 3000, 0);
            idle_--;
            if (closing_ || (!woke && waiting_.empty()))
                break;
            continue;
        }
        ReleaseSRWLockExclusive(&lock_);
        t->started = GetTickCount64();
        t->state = Ticket::Running;
        Result r = convert(t->job);
        t->took = GetTickCount64() - t->started;
        t->state = Ticket::Finished;
        t->done(*t, r);
        AcquireSRWLockExclusive(&lock_);
        running_[(int)lane_of(t->job.from, t->job.to)]--;
        total_--;
        WakeAllConditionVariable(&changed_);
    }
    threads_--;
    WakeAllConditionVariable(&changed_);
    ReleaseSRWLockExclusive(&lock_);
}
