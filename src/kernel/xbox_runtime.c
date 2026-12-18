/* Guest memory reserved for the runtime. The loader supplies the end of all
 * loaded sections, including non-code sections. The fixed main TLS area is
 * the upper bound. None of these pages may be lent to the game heap. */
#include "kernel.h"
#include "kernel_bridge.h"
#include "xbox_heap_internal.h"
#include "guest_callers.h"
#include <string.h>

enum {
    PAGE_BYTES = 4096,
    STACK_BYTES = 512 * 1024,
    STACK_STRIDE = PAGE_BYTES + STACK_BYTES,  /* inaccessible page below each stack */
    STACK_COUNT = 8,
    TIB_COUNT = STACK_COUNT + 2,             /* timer and USB use their own stack slices */
    TIB_BYTES = 2 * PAGE_BYTES,
    LAUNCH_BYTES = 2 * PAGE_BYTES,
    REGION_BYTES = STACK_COUNT * STACK_STRIDE + TIB_COUNT * TIB_BYTES + LAUNCH_BYTES
};

static uint32_t stacks, tibs, tls_bytes;
static unsigned char stack_used[STACK_COUNT], tib_used[TIB_COUNT];

/* Called once per mapping, before any guest thread starts. */
int xbox_RuntimeInit(uint32_t image_end, uint32_t tls_size)
{
    DWORD old;
    uint32_t start;
    if (!image_end || image_end > XBOX_MAIN_TLS_DATA || tls_size > XBOX_TLS_TEMPLATE_BYTES)
        return 0;
    start = (image_end + 0xFFFFu) & ~0xFFFFu;
    if (start > XBOX_MAIN_TLS_DATA - REGION_BYTES) return 0;
    for (unsigned i = 0; i < STACK_COUNT; i++) {
        uint32_t guard = start + i * STACK_STRIDE;
        if (!VirtualProtect(XBOX_TO_NATIVE_NONNULL(guard), PAGE_BYTES, PAGE_NOACCESS, &old)) {
            while (i) {
                guard = start + --i * STACK_STRIDE;
                VirtualProtect(XBOX_TO_NATIVE_NONNULL(guard), PAGE_BYTES, PAGE_READWRITE, &old);
            }
            return 0;
        }
    }
    stacks = start;
    xbox_guest_stack_layout(start, STACK_STRIDE, STACK_COUNT, PAGE_BYTES);
    tibs = start + STACK_COUNT * STACK_STRIDE;
    tls_bytes = tls_size;
    memset(stack_used, 0, sizeof stack_used);
    memset(tib_used, 0, sizeof tib_used);
    return 1;
}

uint32_t xbox_LaunchDataPage(void)
{
    _Static_assert(sizeof(XBOX_LAUNCH_DATA_PAGE) + sizeof(((XBOX_LAUNCH_DATA_PAGE *)0)->LaunchData)
                   <= LAUNCH_BYTES, "launch page and extra payload");
    return tibs + TIB_COUNT * TIB_BYTES;
}

/* The creator can be allocating while a previous worker exits without the
 * guest lock. Publish each slot only after its owner has finished with it. */
static int claim(unsigned char *used, int count)
{
    for (int i = 0; i < count; i++)
        if (!__atomic_test_and_set(&used[i], __ATOMIC_ACQUIRE)) return i;
    return -1;
}

static void release(unsigned char *used, unsigned count, uint32_t first,
                    uint32_t stride, uint32_t address)
{
    if (address < first || (address - first) % stride) return;
    unsigned index = (address - first) / stride;
    if (index < count) __atomic_clear(&used[index], __ATOMIC_RELEASE);
}

uint32_t xbox_ThreadStackSize(void) { return STACK_BYTES; }

/* Timer and USB slices are inside the fixed stack. Exclude unused
 * worker slots and the inaccessible page below each live stack. */
uint32_t xbox_runtime_stack_bytes(void)
{
    uint32_t bytes = XBOX_STACK_SIZE;
    for (int i = 0; i < STACK_COUNT; i++)
        if (__atomic_load_n(&stack_used[i], __ATOMIC_ACQUIRE)) bytes += STACK_BYTES;
    return bytes;
}

uint32_t xbox_AllocThreadStack(void)
{
    int slot = claim(stack_used, STACK_COUNT);
    if (slot < 0) return 0;
    uint32_t base = stacks + slot * STACK_STRIDE + PAGE_BYTES;
    memset(XBOX_TO_NATIVE_NONNULL(base), 0, STACK_BYTES);
    return base + STACK_BYTES - 16;
}

void xbox_FreeThreadStack(uint32_t top)
{
    release(stack_used, STACK_COUNT, stacks + STACK_STRIDE - 16, STACK_STRIDE, top);
}

void xbox_FreeThreadTib(uint32_t tib)
{
    release(tib_used, TIB_COUNT, tibs, TIB_BYTES, tib);
}

/* Copy the loader's TLS template and KPCR, then point the new thread at
 * its own CRT data, KTHREAD and TLS storage. */
uint32_t xbox_AllocThreadTib(void)
{
    enum { tib_size = 0x40, thread_size = 64, kthread_size = 0x100, tls_data_size = 0x1000 };
    _Static_assert(sizeof(XBOX_KPCR_PREFIX) <= tib_size, "KPCR backing");
    _Static_assert(sizeof(XBOX_KTHREAD_PREFIX) <= kthread_size, "KTHREAD backing");
    _Static_assert(tib_size + XBOX_TLS_TEMPLATE_BYTES + thread_size + kthread_size +
                   tls_data_size <= TIB_BYTES, "thread state fits its slot");
    if (!tls_bytes) return 0;
    int slot = claim(tib_used, TIB_COUNT);
    if (slot < 0) return 0;
    uint32_t tib = tibs + slot * TIB_BYTES;
    uint32_t block = tib + tib_size, thread_data = block + tls_bytes;
    uint32_t kthread = thread_data + thread_size;
    uint32_t main_thread = BRIDGE_FIELD32(XBOX_TIB_MAIN, XBOX_KPCR_PREFIX, PrcbData.CurrentThread);

    memset(XBOX_TO_NATIVE_NONNULL(tib), 0, TIB_BYTES);
    memcpy(XBOX_TO_NATIVE_NONNULL(tib), XBOX_TO_NATIVE_NONNULL(XBOX_TIB_MAIN), tib_size);
    memcpy(XBOX_TO_NATIVE_NONNULL(block), XBOX_TO_NATIVE_NONNULL(XBOX_TLS_TEMPLATE), tls_bytes);
    BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, NtTib.ExceptionList) = 0xFFFFFFFFu;
    BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, NtTib.Self) = tib;
    BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, NtTib.StackBase) = thread_data;
    BRIDGE_MEM32(block) = thread_data;
    if (main_thread)
        memcpy(XBOX_TO_NATIVE_NONNULL(kthread), XBOX_TO_NATIVE_NONNULL(main_thread), kthread_size);
    BRIDGE_FIELD32(kthread, XBOX_KTHREAD_PREFIX, TlsData) = kthread + kthread_size;
    BRIDGE_FIELD32(tib, XBOX_KPCR_PREFIX, PrcbData.CurrentThread) = kthread;
    return tib;
}
