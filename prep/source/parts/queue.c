/* prep.c, part: the queue between the producer and the consumer.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ the queue */

static int flush_full(PrepJob *j);
static int request_flush(PrepJob *j);

/* [P] Adds an item, waiting while the ring is full. */
static int push(PrepJob *j, const Item *it)
{
    const uint64_t t0 = now_us(j);
    while (LOAD(j->head) - LOAD(j->tail) >= RING) {
        if (stopped(j))
            return PREP_ERROR;
        j->opt.sleepUs(1000);
    }
    j->st.produceWaitMs += ms_since(j, t0);
    const uint32_t h = j->head;
    j->ring[h % RING] = *it;
    STORE(j->head, h + 1);
    j->produced++;
    return 0;
}

/* [P] Waits until the consumer has handled everything queued. */
static int wait_drained(PrepJob *j)
{
    const uint64_t t0 = now_us(j);
    while (LOAD(j->consumed) != j->produced) {
        if (stopped(j))
            return PREP_ERROR;
        j->opt.sleepUs(1000);
    }
    j->st.drainMs += ms_since(j, t0);
    return 0;
}

/* [P] A free picture buffer. */
static int free_slot(PrepJob *j)
{
    const uint64_t t0 = now_us(j);
    for (;;) {
        for (int i = 0; i < PIC_SLOTS; i++)
            if (!LOAD(j->picBusy[i])) {
                j->st.produceWaitMs += ms_since(j, t0);
                return i;
            }
        if (stopped(j))
            return -1;
        j->opt.sleepUs(1000);
    }
}
