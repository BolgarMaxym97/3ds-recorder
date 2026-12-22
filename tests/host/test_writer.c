/* Exercise the actual recording writer with a fake SD and clock. */
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include "../../sysmod/source/write_check.h"
#include "../../sysmod/source/pace30.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef int32_t Result;
#define KB 1024u
#define MB (1024u*KB)
#define REPLAY_DATA_OFF MB
#define REPLAY_BYTES (8ull*MB)
#define CHUNK_ALLOC (32ull*MB)
#define MIN_SD_FREE_MB 64u
#define SYSCLOCK_ARM11 1000000ull
#define INFO_EVERY_US 5000000u
#define LOG_BUF (16*KB)
#define FS_WRITE_FLUSH 1
#define REC_OLD30 2
#define R_FAILED(x) ((x)<0)
#define R_SUCCEEDED(x) ((x)>=0)
static struct { bool replayPair; } g_captureBudget;
static bool g_fastPair, g_bottomDelta, g_bgrPair, g_smashPair;
static unsigned eventWaits;
#define LightEvent_WaitTimeout(e,ns) do { eventWaits++; svcSleepThread(ns); } while (0)
static u64 g_recStartTick;
#define TicksToUs64(t) (t)
static bool g_recording=true,g_replay,g_writerBusy,g_writerActive=true,g_old30=true,g_pairOn,g_powerOffQuiet;
static u64 g_allocated,g_written,g_w,g_r,g_writeTicks,clockUs;
static u32 g_block=MB/2,g_ringSize=4*MB,g_pairs,g_sdBusyMs,g_growCount,g_growMaxMs;
static u32 g_growing,g_growSteps,g_growLast,g_writeGrowBlocks,g_writeGrowMs,g_writeMaxMs,g_writeMaxGrow;
static u32 g_file=1,g_infoFile=2,g_writeFlags=1,g_logLen,freeMb=2048,checks,writes,infos,flushes;
static unsigned char g_ring[8*MB];
static struct {u32 sdLimitKb;} g_cfg;
static struct {u32 sdFreeMb;} g_shared;
static Result g_writeRc,growRc;
static bool shortWrite;
static jmp_buf idle;
static u64 Ticks(void) { return clockUs; }
static u32 TicksToUs(u64 t) { return (u32)t; }
static u32 SdFreeMb(void) { checks++; clockUs+=85000; return freeMb; }
static u32 writeUs=90000;
static u32 growUs=50000;
static Result FSFILE_SetSize(u32 h,u64 size)
{
    assert(h==1 && size>g_allocated && size<=g_allocated+CHUNK_ALLOC);
    clockUs+=growUs;
    return growRc;
}
static Result FSFILE_Write(u32 h,u32 *done,u64 at,const unsigned char *src,u32 n,u32 flags)
{
    assert(h==1 && flags==1 && src>=g_ring && src+n<=g_ring+g_ringSize);
    assert(g_replay ? at+n<=REPLAY_DATA_OFF+REPLAY_BYTES : at+n<=g_allocated);
    *done=n-shortWrite;
    writes++;
    clockUs+=writeUs;
    return 0;
}
static void LogFlush(void) { flushes++; g_logLen=0; }
static void WriteInfo(void) { assert(g_r==g_written); infos++; }
static void svcSleepThread(s64 ns) { assert(ns==4000000); longjmp(idle,1); }
#include "../../sysmod/source/parts/writer.c"

static void drain(u32 bytes)
{
    g_w+=bytes;
    if (!setjmp(idle)) WriterMain(NULL);
    assert(!g_writerBusy && g_w==g_r);
}
int main(void)
{
    g_allocated=512ull*MB;
    g_io.pendingMarker=true;
    drain(0);
    assert(!writes && infos==1 && !g_io.pendingMarker);
    g_io.pendingMarker=true;
    WriterFlushTail();
    assert(!writes && infos==2 && !g_io.pendingMarker);
    WriterFlushTail();
    assert(infos==2);
    for (unsigned i=0;i<400;i++) drain(MB);
    assert(g_written==400ull*MB && !checks && infos>10 && !g_infoFailures);
    g_logLen=50;
    clockUs+=6000000;
    drain(g_block);
    assert(!flushes);
    drain(g_block);
    assert(flushes==1 && !eventWaits);
    assert(g_io.stalls[0].ms==90 && g_io.stalls[0].beforeKB==1024 && g_io.stalls[0].afterKB==512);
    g_bottomDelta=true;
    drain(g_block);
    assert(eventWaits==1);
    g_bottomDelta=false;
    g_recording=false;
    clockUs+=6000000;
    g_logLen=50;
    u32 checkpoint=infos;
    drain(g_block);
    assert(infos==checkpoint && flushes==1);
    g_recording=true;
    g_pairOn=true;
    drain(2*MB);
    assert(g_pairs==2);
    g_allocated=g_written;
    g_checkedExtent=g_allocated;
    drain(MB);
    assert(g_growCount==1 && g_freeMaxUs==85000 && checks==1);
    g_allocated=g_written;
    growRc=-1;
    assert(WriterGrow(g_written+1)<0 && g_allocated==g_written);
    growRc=0;
    /* one failed free-space query does not end a recording: the allocation decides */
    const u64 extent=g_allocated;
    freeMb=UINT32_MAX;
    growRc=-1;
    assert(WriterGrow(g_written+1)<0 && g_allocated==extent);
    growRc=0;
    const u32 known=g_shared.sdFreeMb;
    assert(!WriterGrow(g_written+1) && g_allocated==extent+CHUNK_ALLOC && !g_noGrowth && g_shared.sdFreeMb==known);
    g_allocated=extent;
    freeMb=MIN_SD_FREE_MB;
    assert(WriterGrow(g_written+1)<0);
    freeMb+=16;
    g_w+=125;
    WriterFlushTail();
    assert(g_noGrowth && g_w==g_r && g_shared.sdFreeMb==64 && !g_writeRc);
    g_written=g_r=g_w=0;
    g_allocated=16ull*MB;
    g_checkedExtent=0;
    freeMb=64;
    drain(MB);
    assert(!g_sdStop);
    for (unsigned i=0;i<12;i++) drain(MB);
    assert(g_sdStop && !g_writeRc);
    g_noGrowth=false;
    freeMb=MIN_SD_FREE_MB+33;
    assert(!WriterGrow(g_allocated+1) && g_noGrowth && g_shared.sdFreeMb==65);
    g_old30=false;
    g_fastPair=true;
    g_ringSize=8*MB;
    g_r=g_w=g_written=0;
    g_noGrowth=false;
    g_allocated=128ull*MB;
    u32 prevPairs=g_pairs;
    drain(3*g_block);
    assert(g_pairs==prevPairs+1 && g_io.slow && g_io.worstKB==512);
    writeUs=190000;
    drain(3*g_block);
    assert(g_io.slowPairs==1 && !g_io.pairSlow);
    drain(3*g_block);
    assert(g_io.pairSlow);
    prevPairs=g_pairs;
    drain(3*g_block);
    assert(g_pairs==prevPairs);
    writeUs=90000;
    g_fastPair=false;
    u32 fast=0;
    assert(next_extent_mb(8,610,&fast)==4 && next_extent_mb(4,65,&fast)==4);
    for (u32 n=4;n<=32;n*=2) {
        assert(next_extent_mb(n,18,&fast)==n && next_extent_mb(n,24,&fast)==n);
        assert(next_extent_mb(n,25,&fast)==n && !fast);
        for (int i=0;i<2;i++) assert(next_extent_mb(n,1,&fast)==n);
        assert(next_extent_mb(n,1,&fast)==(n==32?32:n*2));
    }
    g_block=128*KB;
    g_ringSize=768*KB;
    g_bgrPair=g_bottomDelta=true;
    freeMb=1024;
    g_sdStop=g_noGrowth=g_pairOn=false;
    writeUs=25000;
    g_io=(WriterTiming){0};
    g_w=g_r=g_written=0;
    g_allocated=g_checkedExtent=16*MB;
    g_lastInfoTick=Ticks();
    clockUs+=4500000;
    drain(g_block);
    assert(g_io.earlyInfo==1 && g_io.events==1);
    g_logLen=100;
    const u32 oldFlushes=flushes;
    for (unsigned i=0;i<4100;i++) drain(g_block);
    assert(flushes==oldFlushes && g_logLen==100);
    g_logLen=0;
    assert(g_allocated>512ull*MB && g_io.early>10 && !g_sdStop && !g_writeRc);
    writeUs=90000;
    g_bgrPair=false;
    g_smashPair=true;
    g_io=(WriterTiming){0};
    for (u32 i=0; i<75; ++i) WriterEvent(Ticks(),i,0);
    assert(g_io.events==75 && g_io.timeline[63].ms==63 && !g_io.fixedStall);
    g_smashPair=false;
    WriterEvent(Ticks(),88,1);
    assert(g_io.events==75);
    growUs=610000;
    g_io=(WriterTiming){0};
    g_w=g_r=g_written=14*MB;
    g_allocated=16*MB;
    g_checkedExtent=g_allocated;
    g_lastInfoTick=Ticks();
    freeMb=1024;
    drain(g_block);
    assert(g_io.early==1 && g_allocated==32*MB);
    g_w=g_r=g_written=31*MB;
    assert(g_io.slowGrows==1 && g_io.samples[0].ms==610 && g_io.samples[0].mb==16);
    assert(g_io.samples[0].kb==0 && g_io.step==32);
    drain(g_block);
    assert(g_allocated==64*MB && g_io.samples[1].mb==32);
    g_w=g_r=g_written=63*MB;
    g_sdStop=false;
    growRc=-1;
    drain(g_block);
    assert(g_sdStop && g_noGrowth && !g_writeRc && g_allocated==64*MB);
    growRc=0;
    g_replay=true;
    assert(WriterGrow(g_allocated+1)==0);
    g_written=REPLAY_BYTES-10;
    g_r=g_ringSize-4;
    g_w=g_r+20;
    u32 before=writes;
    WriterFlushTail();
    assert(writes==before+3 && !g_writeRc);
    shortWrite=true;
    g_w+=20;
    WriterFlushTail();
    assert(g_writeRc<0);
    puts("test_writer: ok");
}
