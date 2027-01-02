#include "download_queue.hh"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>


namespace presenter {

namespace {

double job_progress_fraction(const dl::Progress& p) {
    if (p.total_bytes > 0)
        return std::clamp(static_cast<double>(p.bytes) / static_cast<double>(p.total_bytes), 0.0, 1.0);
    if (p.total_tracks > 0)
        return std::clamp(static_cast<double>(p.done_tracks) / static_cast<double>(p.total_tracks), 0.0, 1.0);
    return 0.0;
}

} // namespace

double QueueSnapshot::running_fraction() const {
    return running > 0 ? job_progress_fraction(progress) : 0.0;
}

double QueueSnapshot::fraction() const {
    if (jobs.empty()) return 0.0;
    double weighted = 0.0, weight_total = 0.0;
    for (const Job& j : jobs) {
        double weight = static_cast<double>(j.tracks_total > 0 ? j.tracks_total : j.item.tracks);
        if (weight <= 0.0) weight = 1.0;
        double f = 0.0;
        switch (j.status) {
        case JobStatus::Done: f = 1.0; break;
        case JobStatus::Failed:
            // Partial tracks of a failed job were still downloaded; count them
            // honestly instead of treating the failure as completion.
            if (j.tracks_total > 0)
                f = std::clamp(static_cast<double>(j.tracks_done) / static_cast<double>(j.tracks_total), 0.0, 1.0);
            break;
        case JobStatus::Running: f = job_progress_fraction(progress); break;
        case JobStatus::Waiting: f = 0.0; break;
        }
        weighted += weight * f;
        weight_total += weight;
    }
    return weight_total > 0.0 ? std::clamp(weighted / weight_total, 0.0, 1.0) : 0.0;
}

struct DownloadQueue::State {
    mutable std::mutex m;
    mutable std::condition_variable idle_cv;
    std::vector<Job> jobs;
    bool active = false;
    bool stopping = false;
    std::atomic<bool> cancel{false};   // set on shutdown; passed to the downloader
    dl::Progress progress;
    std::string note;
    QueueContext ctx;
    Runner runner;
    Wake wake;

    void notify() {
        Wake w;
        { std::lock_guard<std::mutex> lk(m); w = wake; }
        if (w) w();   // outside the lock: the interface may call snapshot() from inside
    }

    // Progress of the running job (from the download threads or from a runner).
    void report(const dl::Progress& p) {
        {
            std::lock_guard<std::mutex> lk(m);
            if (!p.error.empty()) {
                // A failure has to replace the meter, not sit behind it: a bar frozen at 0 % says "slow", and a
                // 401 does not mean slow.
                note = p.error;
                for (Job& j : jobs)
                    if (j.status == JobStatus::Running) j.error = p.error;
            } else {
                progress = p;
                for (Job& j : jobs) {
                    if (j.status != JobStatus::Running) continue;
                    if (p.done_tracks > j.tracks_done) j.tracks_done = p.done_tracks;
                    if (p.total_tracks > j.tracks_total) j.tracks_total = p.total_tracks;
                }
            }
        }
        notify();
    }
};

DownloadQueue::DownloadQueue() : st_(std::make_shared<State>()) {}

DownloadQueue::~DownloadQueue() {
    // Stop picking new jobs and abort the one in flight; the transfer code
    // polls `cancel` through QobuzApi and returns promptly. Joining here keeps
    // the worker from touching the account pool or UI after `run()` unwinds
    // (the old detached thread was a use-after-free on quit during a download).
    {
        std::lock_guard<std::mutex> lk(st_->m);
        st_->stopping = true;
        st_->cancel.store(true, std::memory_order_relaxed);
    }
    dl::set_progress_sink(nullptr);
    // A worker that outlives us must not ring a doorbell that no longer exists.
    set_wake(nullptr);
    if (worker_.joinable()) worker_.join();
}

void DownloadQueue::set_wake(Wake wake) {
    std::lock_guard<std::mutex> lk(st_->m);
    st_->wake = std::move(wake);
}

void DownloadQueue::set_runner(Runner runner) {
    std::lock_guard<std::mutex> lk(st_->m);
    st_->runner = std::move(runner);
}

void DownloadQueue::spawn(const std::shared_ptr<State>& st) {
    if (worker_.joinable()) worker_.join();   // previous run finished; reap before reusing the slot
    worker_ = std::thread([st] { worker(st); });
}

void DownloadQueue::worker(std::shared_ptr<State> st) {
    kb::QobuzApiService* svc = nullptr;   // authenticated lazily, once per worker run
    std::string country;
    bool auth_failed = false;

    for (;;) {
        Job job;
        QueueContext ctx;
        Runner runner;
        {
            std::lock_guard<std::mutex> lk(st->m);
            auto it = st->stopping ? st->jobs.end()
                : std::find_if(st->jobs.begin(), st->jobs.end(),
                               [](const Job& j) { return j.status == JobStatus::Waiting; });
            if (it == st->jobs.end()) {
                // Cleared under the same lock enqueue() takes, so an enqueue right after this sees "not active".
                st->active = false;
                st->progress = dl::Progress{};
                st->idle_cv.notify_all();
                break;
            }
            it->status = JobStatus::Running;
            it->tracks_done = 0;
            it->tracks_total = it->item.tracks;
            job = *it;
            ctx = st->ctx;
            runner = st->runner;
            st->progress = dl::Progress{};
            st->progress.label = job.item.title;
        }
        st->notify();

        bool ok = false;
        std::string error;
        if (runner) {
            ok = runner(job.item, [&](const dl::Progress& p) { st->report(p); });
        } else if (ctx.pool) {
            if (!svc && !auth_failed) {
                for (int idx : ctx.pool->candidates(ctx.selector)) {
                    auto s = ctx.pool->acquire(idx);
                    if (!s.ok()) {
                        account::Failure f = account::classify(s.error());
                        ctx.pool->record_fail(idx, f, s.error().message);
                        error = s.error().message;
                        if (!account::should_failover(f)) break;
                        continue;
                    }
                    ctx.pool->record_ok(idx);
                    svc = s.value();
                    // The country tier the files land under must be the account that actually fetched them, or the
                    // library catalogue would record a region the bytes never came from.
                    country = ctx.pool->config().accounts[static_cast<size_t>(idx)].country;
                    error.clear();
                    break;
                }
                if (!svc) {
                    auth_failed = true;
                    if (error.empty()) error = "No account could authenticate";
                }
            }
            if (svc) ok = dl::run(*svc, job.item.id, ctx.quality, ctx.download_dir, country, ctx.concurrency, true, true, &st->cancel);
            else if (error.empty()) error = "No account could authenticate";
        } else {
            error = "No account configured";
        }

        {
            std::lock_guard<std::mutex> lk(st->m);
            // Found again by id: a clear_finished() while this ran may have shifted the indices.
            auto it = std::find_if(st->jobs.begin(), st->jobs.end(), [&](const Job& j) {
                return j.item.id == job.item.id && j.status == JobStatus::Running;
            });
            if (it != st->jobs.end()) {
                it->status = ok ? JobStatus::Done : JobStatus::Failed;
                if (ok) {
                    if (it->tracks_total <= 0 && it->item.tracks > 0) it->tracks_total = it->item.tracks;
                    if (it->tracks_total > 0) it->tracks_done = it->tracks_total;
                } else if (it->error.empty()) {
                    it->error = error.empty() ? "Download failed" : error;
                }
            }
            if (!ok) st->note = error.empty() ? "Failed: " + job.item.title : error;
            else st->note.clear();
        }
        st->notify();
    }
    st->notify();
}

void DownloadQueue::enqueue(const QueueContext& ctx, const std::vector<QueueItem>& items) {
    bool start = false;
    bool use_real_sink = false;
    {
        std::lock_guard<std::mutex> lk(st_->m);
        st_->ctx = ctx;
        for (const QueueItem& it : items) {
            const bool dup = std::any_of(st_->jobs.begin(), st_->jobs.end(), [&](const Job& j) {
                return j.item.id == it.id && (j.status == JobStatus::Waiting || j.status == JobStatus::Running);
            });
            if (dup) continue;
            // A finished or failed job of the same item is replaced: downloading it again is a new job.
            st_->jobs.erase(std::remove_if(st_->jobs.begin(), st_->jobs.end(), [&](const Job& j) {
                return j.item.id == it.id && (j.status == JobStatus::Done || j.status == JobStatus::Failed);
            }), st_->jobs.end());
            Job j;
            j.item = it;
            st_->jobs.push_back(std::move(j));
        }
        st_->note.clear();
        st_->cancel.store(false, std::memory_order_relaxed);
        if (!st_->active) { st_->active = true; start = true; }
        use_real_sink = !st_->runner;
    }
    if (use_real_sink) {
        std::weak_ptr<State> weak = st_;
        dl::set_progress_sink([weak](const dl::Progress& p) {
            if (auto s = weak.lock()) s->report(p);
        });
    }
    st_->notify();
    if (start) spawn(st_);
}

void DownloadQueue::retry(const std::string& id) {
    bool start = false;
    {
        std::lock_guard<std::mutex> lk(st_->m);
        for (Job& j : st_->jobs)
            if (j.item.id == id && j.status == JobStatus::Failed) {
                j.status = JobStatus::Waiting;
                j.error.clear();
                j.tracks_done = 0;
                j.tracks_total = j.item.tracks;
            }
        const bool any = std::any_of(st_->jobs.begin(), st_->jobs.end(),
                                     [](const Job& j) { return j.status == JobStatus::Waiting; });
        if (any) st_->cancel.store(false, std::memory_order_relaxed);
        if (any && !st_->active) { st_->active = true; start = true; }
    }
    st_->notify();
    if (start) spawn(st_);
}

QueueSnapshot DownloadQueue::snapshot() const {
    std::lock_guard<std::mutex> lk(st_->m);
    QueueSnapshot s;
    s.jobs = st_->jobs;
    s.active = st_->active;
    s.progress = st_->progress;
    s.note = st_->note;
    for (const Job& j : s.jobs) {
        switch (j.status) {
        case JobStatus::Waiting: ++s.waiting; break;
        case JobStatus::Running: ++s.running; break;
        case JobStatus::Done:    ++s.done; break;
        case JobStatus::Failed:  ++s.failed; break;
        }
        const int jt = j.tracks_total > 0 ? j.tracks_total : j.item.tracks;
        if (jt > 0) {
            s.tracks_total += jt;
            if (j.status == JobStatus::Done) s.tracks_done += jt;
            else if (j.status == JobStatus::Running || j.status == JobStatus::Failed)
                s.tracks_done += std::clamp(j.tracks_done, 0, jt);
        }
        s.est_bytes_total += j.item.est_bytes;
    }
    return s;
}

void DownloadQueue::clear_finished() {
    {
        std::lock_guard<std::mutex> lk(st_->m);
        st_->jobs.erase(std::remove_if(st_->jobs.begin(), st_->jobs.end(), [](const Job& j) {
            return j.status == JobStatus::Done || j.status == JobStatus::Failed;
        }), st_->jobs.end());
        if (!st_->active) st_->note.clear();
    }
    st_->notify();
}

void DownloadQueue::wait_idle() const {
    std::unique_lock<std::mutex> lk(st_->m);
    st_->idle_cv.wait(lk, [&] { return !st_->active; });
}

} // namespace presenter
