#include "../../sysmod/source/write_check.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    /* prep_target_mb: free, have, keep, cap */
    assert(prep_target_mb(UINT32_MAX, 256, 256, 1024) == 256);   /* the card did not answer */
    assert(prep_target_mb(100, 0, 256, 1024) == 0 && prep_target_mb(100, 256, 256, 1024) == 256);
    assert(prep_target_mb(383, 0, 256, 1024) == 0 && prep_target_mb(384, 0, 256, 1024) == 128);
    assert(prep_target_mb(660, 0, 256, 1024) == 384);            /* whole 32 MB steps, 256 stay free */
    assert(prep_target_mb(1000, 0, 256, 1024) == 512 && prep_target_mb(1791, 0, 256, 1024) == 512);
    assert(prep_target_mb(1792, 0, 256, 1024) == 1024 && prep_target_mb(90000, 0, 256, 1024) == 1024);
    assert(prep_target_mb(90000, 0, 256, 512) == 512);
    assert(prep_target_mb(1536, 256, 256, 1024) == 1024);        /* the same card, 256 of it taken already */
    assert(prep_target_mb(90000, 1024, 256, 1024) == 1024 && prep_target_mb(90000, 1024, 256, 512) == 1024);
    for (uint32_t f = 0; f < 3000; f++)
        for (uint32_t have = 0; have <= 1024; have += 16) {
            const uint32_t t = prep_target_mb(f, have, 256, 1024);
            assert(t >= have && t <= 1024 && (t == have || f - (t - have) >= 256));
        }
    assert(first_file_mb(0, 64, 128) == 0);
    assert(first_file_mb(79, 64, 128) == 0);
    assert(first_file_mb(80, 64, 128) == 16);
    assert(first_file_mb(87, 64, 128) == 23);
    assert(first_file_mb(127, 64, 128) == 63);
    assert(first_file_mb(128, 64, 128) == 64);
    assert(first_file_mb(192, 64, 128) == 128);
    assert(first_file_mb(4096, 64, 128) == 128);
    const uint32_t sizes[] = {32, 12345, 256 * 1024, 512 * 1024};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        uint32_t n = sizes[i];
        assert(checked_write(0, n, n) == 0);
        assert(checked_write(0, 0, n) < 0);
        assert(checked_write(0, n - 1, n) == (int32_t)0xE0000006);
        assert(checked_write(-1, n - 1, n) == -1);
    }
    assert(growth_mb(UINT32_MAX,64,32)==32);   /* the query failed: the allocation decides */
    assert(prep_step_mb(0)==16 && prep_step_mb(120)==8 && prep_step_mb(500)==4);
    for (unsigned mb=0; mb<=4096; ++mb) {
        unsigned n=growth_mb(mb,64,32);
        assert(n<=32 && (!n || n+64<=mb));
        assert(n==(mb<=64 ? 0 : mb>=96 ? 32 : mb-64));
    }
    {   /* 2 MB/s: ten minutes are 1200 MB */
        const uint64_t mb = 1u << 20;
        assert(!space_low(1264, 64, 40 * mb, 40 * mb, 20, 10));
        assert(space_low(1263, 64, 40 * mb, 40 * mb, 20, 10));
        assert(!space_low(764, 64, 540 * mb, 40 * mb, 20, 10));   /* 500 MB more in the file itself */
        assert(space_low(763, 64, 540 * mb, 40 * mb, 20, 10));
        assert(space_low(10, 64, 0, 40 * mb, 20, 10));            /* under the reserve: no wrap */
        assert(!space_low(10, 64, 0, 28 * mb, 14, 10));           /* too early to know the rate */
        assert(!space_low(UINT32_MAX, 64, 0, 40 * mb, 20, 10));   /* the card did not answer */
        assert(!space_low(100, 64, 0, 0, 60, 10));
        assert(!space_low(200000, 64, 0, 3900 * mb, 3600, 10));
    }
    puts("test_write_check: ok");
}
