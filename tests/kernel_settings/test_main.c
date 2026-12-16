/* Pin the guest-visible EEPROM replies independently of the flag names. */
#include <stddef.h>
#include <stdio.h>
#include "kernel/kernel.h"
#include "kernel/kernel_bridge.h"
#include "platform/recomp_log.h"

/* Logging dependencies of kernel_xbox.c, including the section bridges. */
void xbox_log(int level, const char *subsystem, const char *fmt, ...)
{
    (void)level; (void)subsystem; (void)fmt;
}
int kernel_call_count(void) { return 0; }
long kernel_log_budget(void) { return 0; }
void recomp_log_record(unsigned prefix, const char *fmt, ...)
{
    (void)prefix; (void)fmt;
}

struct Query {
    uint32_t return_address;
    uint32_t args[5];
    ULONG type, value, guard, length;
};

static int check_setting(uint32_t index, uint32_t expected)
{
    /* The dispatcher has popped the return address. Initialise every output
     * byte to 0xff so partial DWORD writes cannot pass. */
    struct Query guest = {
        .args = { index, offsetof(struct Query, type), offsetof(struct Query, value),
                  4, offsetof(struct Query, length) },
        .type = UINT32_MAX, .value = UINT32_MAX,
        .guard = UINT32_MAX, .length = UINT32_MAX
    };
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)&guest;
    g_esp = offsetof(struct Query, args);
    g_eax = UINT32_MAX;
    bridge_ExQueryNonVolatileSetting();
    if (guest.guard != UINT32_MAX) {
        fprintf(stderr, "setting %#x: write past the four-byte value\n", index);
        return 1;
    }
    if (g_eax != STATUS_SUCCESS || guest.type != 4 || guest.value != expected || guest.length != 4) {
        fprintf(stderr, "setting %#x: status %#x, type %u, value %#x (expected %#x), length %u\n",
                index, g_eax, (unsigned)guest.type, (unsigned)guest.value, expected,
                (unsigned)guest.length);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failed = check_setting(0x08, 0x00000003);
    failed |= check_setting(0x09, 0x00010001);
    return failed;
}
