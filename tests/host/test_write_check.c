#include "../../sysmod/source/write_check.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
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
    assert(!growth_mb(UINT32_MAX,64,32));
    assert(prep_step_mb(0)==16 && prep_step_mb(120)==8 && prep_step_mb(500)==4);
    for (unsigned mb=0; mb<=4096; ++mb) {
        unsigned n=growth_mb(mb,64,32);
        assert(n<=32 && (!n || n+64<=mb));
        assert(n==(mb<=64 ? 0 : mb>=96 ? 32 : mb-64));
    }
    puts("test_write_check: ok");
}
