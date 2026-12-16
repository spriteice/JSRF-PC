/* Compile the whole walk here so the test can check its private keys. */
#include "mission_walk.c"

int walk_hash_test(void)
{
    fset on = {0};
    estimate e = {0};
    const fact first = { 0, -1, 0, 1 };
    int ok;

    on.w[0] = 0x8000000000000001ull;
    on.w[WORDS - 1] = 2;
    if (state_hash(110, &on) != 0x4B103A82D24B3F20ull) {
        fprintf(stderr, "mission 0110 state hash changed\n");
        return 1;
    }

    /* Fact key 1 starts in slot 52. The next mask exposes bit 26. */
    ok = est_fact(&e, &first, 1) == 0 && e.slots == 64 && e.ids[52] == 0
      && est_grow_keys(&e) == 0 && e.slots == 128 && e.ids[116] == 0
      && est_fact(&e, &first, 0) == 0;
    est_free(&e);
    if (!ok) fprintf(stderr, "mission fact lookup or rehash changed\n");
    return !ok;
}
