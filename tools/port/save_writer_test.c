// Offline check of the Vita save writer core (port/src/save_writer.c):
// coalescing while a write is in flight, failed writes that are retained and
// retried, and the synchronous fallback. Build and run with
// tools/port/save_writer_test.py (or clang -I port/src ...).
#include "save_writer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool sFailMalloc;
// The save writer allocates through this (-DSAVE_WRITER_MALLOC=TestMalloc).
void* TestMalloc(size_t n) { return sFailMalloc ? NULL : malloc(n); }

static int sFailures;
#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                     \
            sFailures++;                                                       \
        }                                                                      \
    } while (0)

static char sDisk[64];       /* what is "on the card" for "save" */
static char sDiskOther[64];  /* ... for any other path */
static const char* sFailPath; /* when set, only this path fails */
static bool sStallWorker;    /* the worker thread is not scheduled */
static int sWrites;          /* write attempts */
static int sOkWrites;
static bool sFailWrites;     /* inject failure */
static bool sWake;           /* the worker has been signalled */
static bool sHaveWorker;
static int sLocksHeld[2];
static void (*sDuringWrite)(void);

static bool WriteFile(const char* path, const uint8_t* data, size_t size)
{
    sWrites++;
    if (sLocksHeld[SAVE_WRITER_QUEUE_LOCK] && sDuringWrite)
        printf("note: queue lock held during write\n");
    if (sDuringWrite) {
        void (*hook)(void) = sDuringWrite;
        sDuringWrite = NULL;
        hook();
    }
    if (sFailWrites || (sFailPath && !strcmp(path, sFailPath)))
        return false;
    char* disk = !strcmp(path, "save") ? sDisk : sDiskOther;
    memset(disk, 0, 64);
    memcpy(disk, data, size);
    sOkWrites++;
    return true;
}
static void Lock(int w) { sLocksHeld[w]++; }
static void Unlock(int w) { sLocksHeld[w]--; }
static void Wake(void) { sWake = true; }
static void Sleep(int ms)
{
    (void)ms;
    if (sWake && !sStallWorker) { // plays the worker thread
        sWake = false;
        SaveWriter_WorkerStep();
    }
}
static void Log(const char* m) { printf("  log: %s\n", m); }

static void Reset(bool worker)
{
    SaveWriterOps ops = { WriteFile, Lock, Unlock, worker ? Wake : NULL, Sleep, Log };
    SaveWriter_Init(&ops);
    memset(sDisk, 0, sizeof(sDisk));
    memset(sDiskOther, 0, sizeof(sDiskOther));
    sFailPath = NULL;
    sStallWorker = false;
    sFailMalloc = false;
    sWrites = sOkWrites = 0;
    sFailWrites = false;
    sWake = false;
    sHaveWorker = worker;
    sDuringWrite = NULL;
}

static void Req(const char* text) { SaveWriter_Request("save", (const uint8_t*)text, strlen(text) + 1); }
static void ReqB(void) { Req("B"); }
static void ReqBC(void) { Req("B"); Req("C"); }

static void TestCoalesceInFlight(void)
{
    printf("coalescing during an in-flight write\n");
    Reset(true);
    Req("A");
    sDuringWrite = ReqBC; // B then C arrive while A is being written
    SaveWriter_WorkerStep();
    CHECK(!strcmp(sDisk, "A"));
    CHECK(SaveWriter_CommitCount() == 1);
    // A committed, but C (newest) is not: the flush must not report done yet.
    CHECK(sWake);
    CHECK(SaveWriter_Flush());
    CHECK(!strcmp(sDisk, "C"));
    CHECK(sOkWrites == 2); // B was coalesced away
    CHECK(SaveWriter_CommitCount() == 2);

    // Coalescing over a pending (never started) request must not advance the watermark.
    Reset(true);
    Req("A");
    Req("B");
    CHECK(SaveWriter_CommitCount() == 0);
    CHECK(sWrites == 0);
    CHECK(SaveWriter_Flush());
    CHECK(!strcmp(sDisk, "B") && sOkWrites == 1);

    // A newer request during a write that then fails supersedes the failed data.
    Reset(true);
    Req("A");
    sFailWrites = true;
    sDuringWrite = ReqB;
    SaveWriter_WorkerStep();
    CHECK(sOkWrites == 0);
    sFailWrites = false;
    CHECK(SaveWriter_Flush());
    CHECK(!strcmp(sDisk, "B"));
}

static void TestFailedWrite(void)
{
    printf("failed write retained and retried\n");
    Reset(true);
    sFailWrites = true;
    Req("A");
    CHECK(!SaveWriter_Flush()); // reports the failure
    CHECK(sWrites >= 2);        // and retried
    CHECK(sDisk[0] == 0);
    CHECK(SaveWriter_CommitCount() == 0);
    sFailWrites = false;
    CHECK(SaveWriter_Flush()); // the retained write goes out now
    CHECK(!strcmp(sDisk, "A"));
    CHECK(SaveWriter_CommitCount() == 1);

    // A later request replaces the retained one.
    Reset(true);
    sFailWrites = true;
    Req("A");
    CHECK(!SaveWriter_Flush());
    sFailWrites = false;
    Req("B");
    CHECK(SaveWriter_Flush());
    CHECK(!strcmp(sDisk, "B"));
}

static void TestSynchronousFallback(void)
{
    printf("synchronous fallback\n");
    Reset(false);
    Req("A");
    CHECK(!strcmp(sDisk, "A"));
    CHECK(SaveWriter_Flush());
    sFailWrites = true;
    Req("B");
    CHECK(!strcmp(sDisk, "A"));
    CHECK(!SaveWriter_Flush()); // a failed inline write is not settled
    sFailWrites = false;
    CHECK(SaveWriter_Flush());
    CHECK(!strcmp(sDisk, "B"));
    CHECK(sLocksHeld[0] == 0 && sLocksHeld[1] == 0);
}

static void TestOtherPath(void)
{
    printf("a failed file is not discarded by a request for another file\n");
    Reset(true);
    sFailPath = "save";
    Req("A");
    SaveWriter_Request("other", (const uint8_t*)"X", 2);
    CHECK(!SaveWriter_Flush()); // "save" never committed
    CHECK(sDisk[0] == 0);
    CHECK(!strcmp(sDiskOther, "X")); // the other file still went out
    sFailPath = NULL;
    CHECK(SaveWriter_Flush()); // the retained "save" is retried
    CHECK(!strcmp(sDisk, "A"));
}

static void TestDelayedWorker(void)
{
    printf("a delayed worker does not exhaust the retry budget\n");
    Reset(true);
    sFailWrites = true;
    Req("A");
    CHECK(!SaveWriter_Flush()); // three real failures
    const int failedWrites = sWrites;
    sFailWrites = false;
    sStallWorker = true;
    CHECK(!SaveWriter_Flush()); // the worker never ran: times out, no attempt made
    CHECK(sWrites == failedWrites);
    sStallWorker = false;
    CHECK(SaveWriter_Flush()); // the retained write is still there
    CHECK(!strcmp(sDisk, "A"));
}

static void TestNoMemory(void)
{
    printf("a failed synchronous write survives an allocation failure\n");
    Reset(true);
    sFailMalloc = true; // the worker path cannot copy: written inline
    sFailWrites = true;
    Req("A");
    CHECK(!SaveWriter_Flush());
    sFailWrites = false;
    CHECK(SaveWriter_Flush()); // retained in the reserve, retried
    CHECK(!strcmp(sDisk, "A"));
}

static void TestTeardownCompletion(void)
{
    printf("a completion made only by the flush is distinguishable\n");
    Reset(true);
    Req("A");
    const unsigned snapshot = SaveWriter_CommitCount(); // taken at run_end
    CHECK(snapshot == 0);
    CHECK(SaveWriter_Flush());
    CHECK(SaveWriter_CommitCount() == 1);
}

int main(void)
{
    TestCoalesceInFlight();
    TestFailedWrite();
    TestSynchronousFallback();
    TestOtherPath();
    TestDelayedWorker();
    TestNoMemory();
    TestTeardownCompletion();
    printf(sFailures ? "FAILED (%d)\n" : "OK\n", sFailures);
    return sFailures ? 1 : 0;
}
