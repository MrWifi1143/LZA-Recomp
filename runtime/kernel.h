// Kernel object types shared by kernel.c and the IPC/service layer.
#pragma once
#include <setjmp.h>

#include "rt.h"

#define STACK_BASE 0x7200000000ull
#define STACK_SIZE 0x0040000000ull

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
    bool signaled;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
#ifdef _WIN32
    uintptr_t host;
#else
    pthread_t host;
#endif
    uint64_t entry, tlr, id;
    uint64_t arg;        // (thread dump: the ThreadType* the SDK passes, for the thread's name)
    uint32_t handle;
    int prio, core;      // core: the ideal core (svcSetThreadCoreMask / CreateThread)
    uint32_t core_mask;  // the cores it may run on
    int run_core;        // the emulated core it holds while running guest code, -1 = none (kernel.c "cores")
    int pinned_cpu;      // (LARECOMP_PIN) the host CPU it was put on + 1, 0 = none
    unsigned pin_epoch;  // (cpupin_epoch() when it was)
    int host_tid;        // (the OS thread id, for thread dumps and schedstat)
    bool core_shared;    // it took run_core beside its owner (that one ran without an svc for too long)
    bool cancel, in_sync_wait;
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint64_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    // kwait's wake-up count (bumped by wake() under g_klock; a waiter spins on it before it sleeps) and whether it
    // sleeps on cond (only then is cond signalled - after g_klock is let go: kernel.c kpost)
    uint32_t wseq;
    bool ksleeping;
    pthread_cond_t core_cv;
    uint64_t kc_t0;         // ([kstats]) when it took its core (TSC) // (kernel.c core_acquire: where it sleeps waiting for an emulated core)
    // in-place reboot (kernel_stop_threads): thread_main's setjmp point, where the thread unwinds to and ends
    jmp_buf unwind;
    bool started, finished;
    KThread *anext;        // every thread of this boot (g_klock)
    // debug (LARECOMP_THREAD_DUMP): the svc this thread is in, -1 when running guest / host code
    volatile int cur_svc;
    uint64_t cur_svc_pc, cur_svc_args[4];
    // hang watch (runtime/hangwatch.c, read from another thread without locks): the ring of its last host calls
    // (dispatch.c), and where host code blocked it (kernel_block_begin: since when, the host return address; 0 = not)
    struct HostCallRing *volatile hcr;
    volatile uint64_t block_ns;
    volatile uintptr_t block_ra;
};

typedef struct KSharedMem {
    KObject obj;
    uint64_t size, guest_addr;  // guest_addr: where the guest mapped it (0 if not mapped)
    void (*on_map)(struct KSharedMem *s);  // HLE owner fills initial contents
    void *owner;
} KSharedMem;

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle);

typedef struct {
    KObject obj;
    uint64_t addr, size;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
KThread *kernel_current_thread(void);
uint64_t kernel_heap_size(void);  // bytes from HEAP_BASE set by SetHeapSize
