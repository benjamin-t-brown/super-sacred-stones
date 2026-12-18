#pragma once
// Platform-neutral core of the Vita background save writer (port/src/save_writer.c).
// The host supplies the locks, the file write and the worker wake-up; the core
// owns the generation bookkeeping, so it can be exercised offline
// (tools/port/save_writer_test.c).
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SAVE_WRITER_QUEUE_LOCK = 0, SAVE_WRITER_IO_LOCK = 1 };

typedef struct SaveWriterOps {
    // Replaces `path` with the data atomically (.tmp/.bak); false on failure.
    bool (*write_file)(const char* path, const uint8_t* data, size_t size);
    // Lock order: IO lock, then QUEUE lock.
    void (*lock)(int which);
    void (*unlock)(int which);
    void (*wake_worker)(void); // NULL when there is no worker thread
    void (*sleep_ms)(int ms);
    void (*log)(const char* message);
} SaveWriterOps;

void SaveWriter_Init(const SaveWriterOps* ops);
// Queues a copy of `data`. A newer request for the same file replaces one that
// has not been committed yet (and inherits what it covered); a request for
// another file never discards a waiting one.
void SaveWriter_Request(const char* path, const uint8_t* data, size_t size);
// Runs one queued write on the calling (worker) thread.
void SaveWriter_WorkerStep(void);
// True once every request made before the call is committed to the card; false
// (logged) when a write keeps failing or the wait timed out. A failed write
// stays retained and is retried by the next flush or request.
bool SaveWriter_Flush(void);
#if defined(FE8_VITA_TEST) || defined(SAVE_WRITER_COUNT)
// Successful commits so far (writes that really reached the card). Test builds
// only: the release build keeps no counter.
unsigned SaveWriter_CommitCount(void);
#endif
