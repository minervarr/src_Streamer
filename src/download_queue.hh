#pragma once
// The download queue: what is waiting, what is running, what finished or failed, and how far the running one is.
// It used to be a process-wide object inside the desktop interface; it is a presenter now, so the phone and the
// desktop show the same queue and the same progress, and it can be tested without a window or a network.
//
// Threading: enqueue() returns at once; a worker thread does the work. snapshot() is safe from any thread. `wake`
// (set_wake) is called, from the worker's thread, after every change, so an interface can ask its loop for a redraw.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "account_pool.hh"
#include "download.hh"

namespace presenter {

struct QueueItem {
    std::string id;
    std::string title;
    std::string type;          // track | album | artist | playlist
    uint64_t est_bytes = 0;
    std::string artist;        // for the detailed list and the summary strip
    int tracks = 0;            // known tracks of this item (1 for a track, 0 when unknown)
};

enum class JobStatus { Waiting, Running, Done, Failed };

struct Job {
    QueueItem item;
    JobStatus status = JobStatus::Waiting;
    std::string error;
    int tracks_done = 0;       // tracks completed within this job (kept after it finishes)
    int tracks_total = 0;      // known tracks of this job (from item or progress)
};

struct QueueSnapshot {
    std::vector<Job> jobs;           // in the order they were added; finished ones stay until cleared
    bool active = false;             // a worker is running
    int waiting = 0, running = 0, done = 0, failed = 0;
    int tracks_done = 0, tracks_total = 0;   // aggregate across the queue, 0 when unknown
    uint64_t est_bytes_total = 0;            // sum of known estimates across the queue
    dl::Progress progress;           // of the running job
    std::string note;                // last problem worth telling the person ("No account could authenticate")
    // 0..1 over the whole queue, weighted by each job's track count when known
    // (one job otherwise). Done jobs count 1, failed jobs only for their partial
    // tracks, the running job by its bytes, waiting jobs 0. A failed queue is
    // therefore not drawn as 100 % complete.
    double fraction() const;
    // 0..1 of the running job (bytes when known, otherwise tracks); 0 otherwise.
    double running_fraction() const;
};

// What the worker needs to talk to the server.
struct QueueContext {
    account::Pool* pool = nullptr;
    account::Selector selector;
    std::string quality;
    std::string download_dir;
    int concurrency = 4;
};

class DownloadQueue {
public:
    // Runs one job. Production code leaves it empty (the real download through the account pool); tests pass a fake.
    // Returns true on success; `progress` may be called to report.
    using Runner = std::function<bool(const QueueItem& item, const std::function<void(const dl::Progress&)>& progress)>;
    using Wake = std::function<void()>;

    DownloadQueue();
    ~DownloadQueue();
    DownloadQueue(const DownloadQueue&) = delete;
    DownloadQueue& operator=(const DownloadQueue&) = delete;

    void set_wake(Wake wake);
    void set_runner(Runner runner);

    // Adds items (starting a worker when none is running). An id already waiting or running is not added twice.
    void enqueue(const QueueContext& ctx, const std::vector<QueueItem>& items);

    QueueSnapshot snapshot() const;
    void clear_finished();                 // forget Done and Failed jobs
    void retry(const std::string& id);     // a Failed job goes back to Waiting (needs the context of the last enqueue)

    // Blocks until the worker is idle. For tests.
    void wait_idle() const;

private:
    struct State;
    static void worker(std::shared_ptr<State> st);
    void spawn(const std::shared_ptr<State>& st);
    std::shared_ptr<State> st_;
    std::thread worker_;
};

} // namespace presenter
