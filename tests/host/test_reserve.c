/* Exercise the actual reserve handoff including rollback and recovery gates. */
#include <assert.h>
#include <stdio.h>
#include "../../sysmod/source/reserve.h"
typedef unsigned long u32;
typedef uint64_t u64;
typedef int Handle,Result;
typedef const char *FS_Path;
#define MB (1024ull*1024)
#define MAX_FILE (3900*MB)
#define R_FAILED(x) ((x)<0)
#define R_SUCCEEDED(x) ((x)>=0)
#define fsMakePath(type,name) (name)
#define NEXT_FS ".next.tmp"
#define REC_PATH_RECORDINGS "/3ds/recorder/recordings"
#define FS_OPEN_READ 1
#define Log(...) ((void)0)
static bool g_recoveryPending,g_shutdownSeen,g_prepThread,g_recording;
static int g_sd,spare[6],live,opens,failOpen,failRename,shortRead,failDelete,failClose;
static u64 g_prepReached;
static int indexOf(const char *name)
{
    if (strstr(name,".reserve218-FFFFFFFE-")) {
        return 4+(strstr(name,"-1.tmp")!=NULL);
    }
    if (strstr(name,".reserve218-FFFFFFFF-")) return 2+(strstr(name,"-1.tmp")!=NULL);
    assert(strstr(name,".reserve218-000EE000-"));
    return strstr(name,"-1.tmp")!=NULL;
}
static int FSUSER_OpenFile(Handle *h,int sd,FS_Path name,int mode,int flags)
{
    (void)sd;(void)mode;(void)flags;
    ++opens;
    *h=indexOf(name)+1;
    return spare[*h-1]?0:-1;
}
static int FSFILE_GetSize(Handle h,u64 *size)
{
    *size=spare[h-1]*MB;
    return 0;
}
static int FSFILE_Read(Handle h,u32 *n,u64 offset,void *buf,u32 count)
{
    uint32_t mb=spare[h-1];
    ReserveTag tag={{'R','3','D','P','O','O','L','1'},h>=5?0xfffffffeu:h>2?UINT32_MAX:0xee000,(h-1)%2,mb,~mb};
    assert(!offset || offset==mb*MB-sizeof(tag));
    memcpy(buf,&tag,count);
    *n=count-(shortRead && offset);
    return 0;
}
static int FSFILE_Close(Handle h){return failClose && h==3?-1:0;}
static int FSUSER_DeleteFile(int sd,FS_Path path)
{
    (void)sd;
    if(strcmp(path,NEXT_FS)){
        const int i=indexOf(path);
        if(!spare[i])return -1;
        spare[i]=0;
        return 0;
    }
    assert(live);
    if(failDelete)return -1;
    live=0;
    return 0;
}
static int FSUSER_RenameFile(int sd,FS_Path from,int dst,FS_Path to)
{
    (void)sd;(void)dst;
    if(failRename)return -1;
    if(!strcmp(from,NEXT_FS)){
        spare[indexOf(to)]=live;live=0;
    }else{
        assert(!live);
        live=spare[indexOf(from)];spare[indexOf(from)]=0;
    }
    return 0;
}
static Handle TakeLeftFile(u64 *bytes)
{
    if(failOpen || !live)return 0;
    *bytes=live*MB;
    return 3;
}
#include "../../sysmod/source/parts/reserve.c"
int main(void)
{
    assert(!reserve_partial(15*MB,true) && !reserve_partial(76*MB+1,true));
    assert(reserve_partial(76*MB,true) && !reserve_partial(76*MB,false));
    assert(reserve_partial(128*MB,false));
    ReserveTag a={{'R','3','D','P','O','O','L','1'},0xee000,0,384,~384u},b=a;
    assert(reserve_valid(&a,&b,a.title,0,384*MB));
    assert(!reserve_valid(&a,&b,42,0,384*MB));
    assert(!reserve_valid(&a,&b,a.title,1,384*MB));
    assert(!reserve_valid(&a,&b,a.title,0,128*MB));
    b.magic[1]=0;
    assert(!reserve_valid(&a,&b,a.title,0,384*MB));
    spare[0]=384;spare[1]=128;
    const char *how="prepared";
    u64 n=0;
    bool *guards[]={&g_recoveryPending,&g_shutdownSeen,&g_prepThread,&g_recording};
    for(int i=0;i<4;i++){
        *guards[i]=true;
        assert(!TakeReserve(0,&n,&how,a.title) && !opens);
        *guards[i]=false;
    }
    shortRead=1;
    assert(!TakeReserve(0,&n,&how,a.title) && !live);
    shortRead=0;failOpen=1;
    assert(!TakeReserve(0,&n,&how,a.title) && !live && spare[0]==384);
    failOpen=0;failRename=1;
    assert(!TakeReserve(0,&n,&how,a.title) && !live && spare[0]==384);
    failRename=0;live=512;g_prepReached=512*MB;
    assert(TakeReserve(3,&n,&how,a.title)==3 && live==512 && spare[0]==384);
    live=76;n=76*MB;failClose=1;
    assert(!TakeReserve(3,&n,&how,a.title) && !n && live==76);
    failClose=0;failDelete=1;n=76*MB;
    assert(TakeReserve(3,&n,&how,a.title)==3 && n==76*MB);
    failDelete=0;
    assert(TakeReserve(3,&n,&how,a.title)==3 && n==384*MB && live==384 && !spare[0]);
    live=0;n=0;
    assert(TakeReserve(0,&n,&how,a.title)==3 && n==128*MB && !spare[1]);
    live=0;n=0;
    assert(!TakeReserve(0,&n,&how,a.title));
    spare[3]=256;
    assert(TakeReserve(0,&n,&how,a.title)==3 && n==256*MB && !spare[3]);
    live=0;n=0;
    spare[2]=384;spare[1]=128;
    assert(TakeReserve(0,&n,&how,a.title)==3 && n==128*MB && spare[2]==384);
    live=0;n=0;
    assert(!TakeReserve(0,&n,&how,0xfffffffeu) && spare[2]==384);
    spare[4]=512;
    assert(TakeReserve(0,&n,&how,0xfffffffeu)==3 && n==512*MB && !spare[4]);
    assert(spare[2]==384);
    live=0;n=0;spare[5]=256;
    assert(TakeReserve(0,&n,&how,0xfffffffeu)==3 && n==256*MB && !spare[5]);
    live=0;n=0;spare[1]=0;
    assert(!TakeOwned(&n,&how,a.title) && spare[2]==384);
    spare[1]=192;
    assert(TakeOwned(&n,&how,a.title)==3 && n==192*MB && !spare[1]);
    /* a nearly full card gets the recorder's own spares back, never a title's */
    for(int i=0;i<6;i++)spare[i]=16;
    g_prepThread=true;
    assert(!ReserveRelease() && spare[2]);
    g_prepThread=false;
    assert(ReserveRelease() && spare[0] && spare[1] && !spare[2] && !spare[3] && !spare[4] && !spare[5]);
    assert(!ReserveRelease());
    puts("test_reserve: ok");
}
