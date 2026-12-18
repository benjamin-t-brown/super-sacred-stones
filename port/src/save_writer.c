#include "save_writer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SAVE_WRITER_MALLOC
void* SAVE_WRITER_MALLOC(size_t size); /* the offline check substitutes a failing allocator */
#else
#define SAVE_WRITER_MALLOC malloc
#endif

enum { SLOTS = 6 };
enum { RESERVE_BYTES = 128 * 1024 };

typedef struct Job {
    char path[1024];
    uint8_t* data;
    size_t size;
    unsigned gen;      /* number of the newest request merged into this job */
    unsigned firstGen; /* number of the oldest request this job still covers */
    bool inReserve;
} Job;

static SaveWriterOps sOps;
/* Waiting jobs, at most one per path: a newer request for the same path
 * replaces the older data (and inherits the older request's firstGen), a
 * request for another path never touches them. */
static Job sSlot[SLOTS];
static bool sUsed[SLOTS];
static bool sFailed[SLOTS]; /* the slot's last attempt failed; it is being retained */
static bool sBusy;          /* a write is in flight (the job is not in a slot) */
static unsigned sBusyFirst;
static unsigned sQueuedGen;      /* newest request made */
static unsigned sFailedAttempts; /* write attempts that failed so far */
static char sLostPath[1024];     /* a failed write that could not be retained */
static unsigned sLostFirst;      /* its firstGen; 0 = none */
/* Storage kept aside so a failed synchronous write can still be retried when
 * malloc has run dry. */
static uint8_t sReserve[RESERVE_BYTES];
static bool sReserveUsed;
#if defined(FE8_VITA_TEST) || defined(SAVE_WRITER_COUNT)
static unsigned sCommits;
#endif

static void LogPath(const char* fmt, const char* path)
{
    char line[1100];
    snprintf(line, sizeof(line), fmt, path);
    if (sOps.log)
        sOps.log(line);
}

void SaveWriter_Init(const SaveWriterOps* ops)
{
    sOps = *ops;
    memset(sSlot, 0, sizeof(sSlot));
    memset(sUsed, 0, sizeof(sUsed));
    memset(sFailed, 0, sizeof(sFailed));
    sBusy = false;
    sBusyFirst = 0;
    sQueuedGen = sFailedAttempts = sLostFirst = 0;
    sLostPath[0] = '\0';
    sReserveUsed = false;
#if defined(FE8_VITA_TEST) || defined(SAVE_WRITER_COUNT)
    sCommits = 0;
#endif
}

// The queue lock is held for everything below until WorkerStep.
static void FreeData(Job* job)
{
    if (job->inReserve)
        sReserveUsed = false;
    else
        free(job->data);
    job->data = NULL;
    job->inReserve = false;
}

static bool CopyData(Job* job, const uint8_t* data, size_t size, bool allowReserve)
{
    job->inReserve = false;
    job->data = SAVE_WRITER_MALLOC(size ? size : 1);
    if (!job->data && allowReserve && !sReserveUsed && size <= sizeof(sReserve)) {
        sReserveUsed = true;
        job->inReserve = true;
        job->data = sReserve;
    }
    if (job->data)
        memcpy(job->data, data, size);
    return job->data != NULL;
}

static int FindSlot(const char* path)
{
    for (int i = 0; i < SLOTS; i++)
        if (sUsed[i] && !strcmp(sSlot[i].path, path))
            return i;
    return -1;
}

static int FreeSlot(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (!sUsed[i])
            return i;
    return -1;
}

// Settles the outcome of one attempt at `job`. Takes ownership of job->data.
static void Settle(Job* job, bool ok)
{
    if (ok) {
#if defined(FE8_VITA_TEST) || defined(SAVE_WRITER_COUNT)
        sCommits++;
#endif
        if (sLostFirst && !strcmp(sLostPath, job->path))
            sLostFirst = 0;
        FreeData(job);
        return;
    }
    sFailedAttempts++;
    const int same = FindSlot(job->path);
    if (same >= 0) {
        // A newer request for this file arrived meanwhile and supersedes the
        // failed data; it also inherits what the failed job covered.
        if (job->firstGen < sSlot[same].firstGen)
            sSlot[same].firstGen = job->firstGen;
        FreeData(job);
        return;
    }
    const int slot = job->data ? FreeSlot() : -1;
    if (slot < 0) {
        FreeData(job);
        if (!sLostFirst || job->firstGen < sLostFirst) {
            snprintf(sLostPath, sizeof(sLostPath), "%s", job->path);
            sLostFirst = job->firstGen;
        }
        return;
    }
    sSlot[slot] = *job;
    sUsed[slot] = true;
    sFailed[slot] = true;
}

void SaveWriter_WorkerStep(void)
{
    sOps.lock(SAVE_WRITER_IO_LOCK);
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    int pick = -1;
    for (int i = 0; i < SLOTS; i++)
        // Fresh requests go first so a file that keeps failing cannot starve
        // the others; then the oldest.
        if (sUsed[i] && (pick < 0 || (sFailed[pick] && !sFailed[i]) ||
                         (sFailed[pick] == sFailed[i] && sSlot[i].gen < sSlot[pick].gen)))
            pick = i;
    if (pick < 0) {
        sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
        sOps.unlock(SAVE_WRITER_IO_LOCK);
        return;
    }
    Job job = sSlot[pick];
    sUsed[pick] = false;
    sFailed[pick] = false;
    sBusy = true;
    sBusyFirst = job.firstGen;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    const bool ok = sOps.write_file(job.path, job.data, job.size);
    LogPath(ok ? "save written: %s" : "can't write %s (kept for retry)", job.path);
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    Settle(&job, ok);
    sBusy = false;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    sOps.unlock(SAVE_WRITER_IO_LOCK);
}

void SaveWriter_Request(const char* path, const uint8_t* data, size_t size)
{
    Job job;
    memset(&job, 0, sizeof(job));
    snprintf(job.path, sizeof(job.path), "%s", path);
    job.size = size;

    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    job.gen = job.firstGen = ++sQueuedGen;
    if (sLostFirst && !strcmp(sLostPath, job.path) && sLostFirst < job.firstGen)
        job.firstGen = sLostFirst; /* a commit of this file covers the lost write too */
    if (sOps.wake_worker && CopyData(&job, data, size, false)) {
        // Coalesce only with a waiting request for the same file; the newer
        // data replaces the older one that never committed.
        int i = FindSlot(job.path);
        if (i >= 0) {
            if (sSlot[i].firstGen < job.firstGen)
                job.firstGen = sSlot[i].firstGen;
            FreeData(&sSlot[i]);
        } else {
            i = FreeSlot();
        }
        if (i >= 0) {
            sSlot[i] = job;
            sUsed[i] = true;
            sFailed[i] = false;
            sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
            sOps.wake_worker();
            return;
        }
        FreeData(&job); /* every slot holds another file: write inline */
    }
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);

    // No worker, no memory or no free slot: write on the caller. The IO lock
    // keeps this serialized with the worker; a failure stays retained.
    sOps.lock(SAVE_WRITER_IO_LOCK);
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    const int same = FindSlot(job.path);
    if (same >= 0) {
        if (sSlot[same].firstGen < job.firstGen)
            job.firstGen = sSlot[same].firstGen;
        FreeData(&sSlot[same]);
        sUsed[same] = false;
        sFailed[same] = false;
    }
    CopyData(&job, data, size, true); /* kept aside before the write, for a retry */
    sBusy = true;
    sBusyFirst = job.firstGen;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    const bool ok = sOps.write_file(path, data, size);
    LogPath(ok ? "save written: %s" : "can't write %s", path);
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    Settle(&job, ok);
    sBusy = false;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    sOps.unlock(SAVE_WRITER_IO_LOCK);
}

bool SaveWriter_Flush(void)
{
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    const unsigned target = sQueuedGen;
    const unsigned baseFailed = sFailedAttempts;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    // Bounded by the time spent waiting for progress, so a wedged card cannot
    // hang quit forever.
    for (int i = 0; i < 20000; i++) {
        sOps.lock(SAVE_WRITER_QUEUE_LOCK);
        bool pending = false, retained = false, fresh = false;
        for (int s = 0; s < SLOTS; s++) {
            if (sUsed[s] && sSlot[s].firstGen <= target) {
                pending = true;
                retained = retained || sFailed[s];
                fresh = fresh || !sFailed[s];
            }
        }
        const bool busy = sBusy;
        const bool covered = pending || (busy && sBusyFirst <= target);
        const bool lost = sLostFirst && sLostFirst <= target;
        const unsigned failures = sFailedAttempts - baseFailed;
        sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
        if (!covered) {
            if (lost) {
                if (sOps.log)
                    sOps.log("save flush failed: a failed write could not be retained");
                return false;
            }
            return true;
        }
        // Give up once three attempts made during this flush really failed.
        if (failures >= 3 && !busy && !fresh) {
            if (sOps.log)
                sOps.log("save flush gave up: write keeps failing");
            return false;
        }
        if (pending && !busy) {
            if (!sOps.wake_worker)
                SaveWriter_WorkerStep();
            else
                sOps.wake_worker();
        }
        sOps.sleep_ms(retained && !busy ? 20 : 1);
    }
    if (sOps.log)
        sOps.log("save flush timed out");
    return false;
}

#if defined(FE8_VITA_TEST) || defined(SAVE_WRITER_COUNT)
unsigned SaveWriter_CommitCount(void)
{
    sOps.lock(SAVE_WRITER_QUEUE_LOCK);
    const unsigned n = sCommits;
    sOps.unlock(SAVE_WRITER_QUEUE_LOCK);
    return n;
}
#endif
