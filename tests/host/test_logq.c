/* app/source/logq_core.h: the app.log queue (whole lines, order kept, overflow counted). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "logq_core.h"

int main(void)
{
    char buf[32], out[32];
    LogQ q;
    uint32_t lost = 99;
    logq_init(&q, buf, sizeof(buf));

    /* empty */
    assert(logq_take(&q, out, &lost) == 0 && lost == 0);

    /* order kept */
    assert(logq_push(&q, "one\n", 4));
    assert(logq_push(&q, "two\n", 4));
    uint32_t n = logq_take(&q, out, &lost);
    assert(n == 8 && memcmp(out, "one\ntwo\n", 8) == 0 && lost == 0);
    assert(q.len == 0);

    /* a line that does not fit is dropped whole and counted; a later short one still fits */
    assert(logq_push(&q, "0123456789012345678901234\n", 26));
    assert(!logq_push(&q, "0123456789\n", 11));
    assert(!logq_push(&q, "abcdefg\n", 8));
    assert(logq_push(&q, "ok\n", 3));
    assert(logq_push(&q, "x\n", 2));   /* exactly full: 26 + 3 + 2 = 31 */
    assert(logq_push(&q, "\n", 1));    /* 32 */
    assert(!logq_push(&q, "\n", 1));
    n = logq_take(&q, out, &lost);
    assert(n == 32 && lost == 3);
    assert(memcmp(out + 26, "ok\nx\n\n", 6) == 0);

    /* the count starts again after a take */
    assert(logq_push(&q, "a\n", 2));
    n = logq_take(&q, out, &lost);
    assert(n == 2 && lost == 0);

    /* urgent past half */
    assert(!logq_urgent(&q));
    assert(logq_push(&q, "0123456789abcdefg", 17));
    assert(logq_urgent(&q));

    /* a line longer than the whole queue */
    logq_take(&q, out, &lost);
    char big[40];
    memset(big, 'z', sizeof(big));
    assert(!logq_push(&q, big, sizeof(big)));
    assert(logq_take(&q, out, &lost) == 0 && lost == 1);

    puts("test_logq: ok");
    return 0;
}
