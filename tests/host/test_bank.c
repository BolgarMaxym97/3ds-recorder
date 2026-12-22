/* Run the actual extra-reserve worker against a sparse mock filesystem. */
#include <assert.h>
#include <stdio.h>
#include "../../sysmod/source/reserve.h"
typedef unsigned long u32;
typedef uint64_t u64;
typedef unsigned Handle;
typedef const char *FS_Path;
typedef struct { unsigned steps; } GrowStat;
#define MB 1048576ull
#define KB 1024u
#define REC_PATH_RECORDINGS "/rec"
#define R_FAILED(x) ((x)<0)
#define R_SUCCEEDED(x) ((x)>=0)
#define fsMakePath(t,p) (p)
#define svcSleepThread(n) ((void)0)
#define threadCreate(...) ((void *)1)
#define FS_OPEN_WRITE 1
#define FS_WRITE_FLUSH 1
#define GROW_NEXT 1
enum { PREP_WORKING,PREP_FAILED };
static struct {u32 prepMb,prepState;} g_shared;
static bool g_prepDone,g_prepStop,g_recording,g_powerOffQuiet,g_shutdownSeen,g_lidShut,g_inPlg;
static bool conflict,left,cancel,shortWrite; /* left: a file from an interrupted fill */
static unsigned deleted,writes,creates,space=2048,g_sd;
static Handle g_prepFile;
static u64 g_prepReached,size,existing,second;
static void *g_prepThread;
static ReserveTag tags[2];
static bool PanelFresh(void) { return true; }
static u32 SdFreeMb(void) { return space; }
static u64 ReserveCheck(const char *p,u32 owner,u32 slot)
{
    if (owner==0xfffffffeu) {
        assert(strstr(p,"FFFFFFFE") && !slot);
        return 0;
    }
    assert(strstr(p,"FFFFFFFF") && owner==UINT32_MAX);
    return slot?second:existing;
}
static int FSUSER_CreateFile(unsigned sd,FS_Path p,int attr,int n)
{
    assert(sd==g_sd && p && !attr && !n);
    ++creates;
    return conflict || left?-1:0;
}
static int FSUSER_OpenFile(Handle *h,unsigned sd,FS_Path p,int flags,int attr)
{
    assert(sd==g_sd && p && flags==FS_OPEN_WRITE && !attr);
    *h=1;
    return 0;
}
static int GrowStep(Handle h,u64 n,int kind,GrowStat *s)
{
    assert(h && kind==GROW_NEXT && n==16*MB*(++s->steps));
    size=n;
    if (cancel) g_prepStop=true;
    return 0;
}
static int FSFILE_Write(Handle h,u32 *n,u64 pos,const ReserveTag *tag,u32 count,int flags)
{
    assert(h && count==sizeof(*tag) && flags && pos==(writes?0:size-count) && writes<2);
    tags[writes++]=*tag;
    *n=count-shortWrite;
    return 0;
}
static int FSFILE_Close(Handle h) { assert(h); return 0; }
static void FSUSER_DeleteFile(unsigned sd,FS_Path path) { assert(sd==g_sd && path); if (size) ++deleted; left=false; }
static Handle TakeReserve(Handle h,u64 *bytes,const char **how,u32 owner)
{
    assert(!h && how && owner==0xfffffffeu);
    *bytes=512*MB;
    return 7;
}
#include "../../sysmod/source/parts/bank.c"

int main(void)
{
    PanelClaim();
    assert(g_prepFile==7 && g_prepReached==512*MB);
    PanelBank(false,false);
    BankMain(NULL);
    assert(g_prepDone && writes==2 && g_bankMb==240 && reserve_valid(tags,tags+1,UINT32_MAX,0,size));
    existing=size; writes=0;
    PanelBank(false,false);
    BankMain(NULL);
    assert(g_bankMb==400 && writes==2 && reserve_valid(tags,tags+1,UINT32_MAX,1,size));
    writes=0;space=1100;
    PanelBank(false,false);
    BankMain(NULL);
    assert(!g_bankMb && creates==2 && !writes);
    space=2048;conflict=true;
    PanelBank(false,false);
    BankMain(NULL);
    assert(creates==3 && !writes);
    /* power lost during a fill: the file left there does not stop the next one */
    conflict=false;left=true;existing=0;
    PanelBank(false,false);
    BankMain(NULL);
    assert(!left && writes==2 && g_bankMb==240);
    existing=240*MB;writes=0;
    cancel=true;deleted=0;
    PanelBank(false,false);
    BankMain(NULL);
    assert(!writes && !g_bankMb && deleted==2 && size==16*MB);
    cancel=false;shortWrite=true;
    PanelBank(false,false);
    BankMain(NULL);
    assert(writes==1 && !g_bankMb && deleted==4 && g_prepFile==7 && g_prepReached==512*MB);
    second=160*MB;shortWrite=false;writes=0;
    PanelBank(false,false);
    BankMain(NULL);
    assert(writes==2 && g_bankMb==656 && reserve_valid(tags,tags+1,0xfffffffeu,0,size));
    writes=0;
    PanelBank(true,true);
    BankMain(NULL);
    assert(writes==2 && g_bankMb==256 && reserve_valid(tags,tags+1,0xfffffffeu,0,size));
    writes=0;
    PanelBank(true,false);
    BankMain(NULL);
    assert(writes==2 && g_bankMb==496);
    writes=0;space=1279;
    PanelBank(true,false);
    BankMain(NULL);
    assert(!writes && !g_bankMb);
    puts("test_bank: ok");
}
