/* Real recovery code against a byte-addressed fake SD. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "r3d_format.h"
#include "../../sysmod/source/write_check.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef int Result, Handle, FS_Path;
#define INFO_MAGIC 0x49443352u
#define BOUNDS 128u
#define KB 1024u
#define MB (1024u * KB)
#define INFO_FS 1
#define NEXT_FS 2
#define REC_DIR_FS "/recordings"
#define R_SUCCEEDED(x) ((x)>=0)
#define R_FAILED(x) ((x)<0)
#define R_DESCRIPTION(x) (-(x))
#define RD_NOT_FOUND 1
#define FS_OPEN_READ 1
#define FS_OPEN_WRITE 2
#define FS_OPEN_CREATE 4
#define fsMakePath(type,path) (path)
#define FSFILE_Close(h) ((void)(h))
#define FSFILE_GetSize(h,out) (*(out)=fakeSize,0)
#define FSFILE_SetSize(h,n) (fakeSize=(n),0)
#define FSFILE_Write(h,out,off,buf,n,flags) write_info(out,off,buf,n)
#define FSUSER_DeleteFile(sd,p) (exists[p]=false)
#define FSUSER_OpenFile(out,sd,p,mode,attr) open_file(out,p,mode)
#define FSUSER_RenameFile(sd,p,dst,path) rename_file(path)
#define FormatName(p,n,t) snprintf(p,n,"%u.r3d",(unsigned)(t))
#define Log(...) ((void)0)
#define codec_xr32_max_size(words) ((words)*2u)
static Handle g_infoFile,g_preInfo;
static u64 g_written,g_bound[BOUNDS],g_recStartMs=1000,fakeSize;
static u32 g_boundN,g_infoFailures;
static bool g_recoveryPending,exists[3],shortWrite;
static struct { unsigned recovered; char recoveredFile[32]; } g_shared;
static unsigned char data[3][512];
static int collisions,readFail;

static Result open_file(Handle *out,int p,int mode)
{
    if (mode & FS_OPEN_CREATE) exists[p]=true;
    *out=p;
    return exists[p]?0:-1;
}
static Result rename_file(const char *name)
{
    assert(exists[NEXT_FS] && strstr(name,".r3d"));
    if (collisions>0) { collisions--; return -2; }
    exists[NEXT_FS]=false;
    return 0;
}
static Result write_info(u32 *out,u64 off,const void *buf,u32 n)
{
    assert(off+n<=512);
    *out=shortWrite?0:n;
    memcpy(data[INFO_FS]+off,buf,*out);
    return 0;
}
static Result FSFILE_Read(Handle h,u32 *out,u64 off,void *buf,u32 n)
{
    if (readFail==h) return -2;
    assert(off+n<=512);
    *out=n;
    memcpy(buf,data[h]+off,n);
    return 0;
}
#define REC_OLD30 2
static struct { bool pendingMarker; } g_io;
#include "../../sysmod/source/parts/recovery.c"

static void setup(void)
{
    g_recoveryPending=false;
    OpenInfo();
    g_infoFile=0;
    exists[NEXT_FS]=true;
    R3dFileHeader fh={.magic=R3D_MAGIC_FILE,.startTimeMs=g_recStartMs};
    memcpy(data[NEXT_FS],&fh,sizeof(fh));
    fakeSize=sizeof(fh);
    for (unsigned i=0;i<4;i++) {
        R3dRecHeader rec={.magic=R3D_MAGIC_FRAME,.len=16,.timeUs=i*33000};
        memcpy(data[NEXT_FS]+fakeSize,&rec,sizeof(rec));
        fakeSize+=sizeof(rec)+16;
    }
}
int main(void)
{
    assert(RingOver()>=RecMax());
    g_io.pendingMarker=true;
    OpenInfo();
    assert(g_infoFile && g_io.pendingMarker && !data[INFO_FS][0]);
    WriteInfo();
    assert(data[INFO_FS][0]);
    CloseInfo();
    g_io.pendingMarker=false;
    setup();
    const u64 original=fakeSize;
    for (readFail=1;readFail<=2;readFail++) {
        g_recoveryPending=false;
        RecoverCutOff();
        assert(g_recoveryPending && exists[INFO_FS] && fakeSize==original);
    }
    readFail=0;
    shortWrite=true;
    g_recoveryPending=false;
    RecoverCutOff();
    assert(g_recoveryPending && fakeSize==original);
    shortWrite=false;
    collisions=22;
    for (int i=0;i<2;i++) {
        g_recoveryPending=false;
        RecoverCutOff();
        assert(g_recoveryPending && exists[INFO_FS] && exists[NEXT_FS] && fakeSize==original-32);
    }
    g_recoveryPending=false;
    RecoverCutOff();
    assert(!g_recoveryPending && !exists[INFO_FS] && !exists[NEXT_FS] && fakeSize==original-32);
    assert(g_shared.recovered==1 && !strcmp(g_shared.recoveredFile,"3000.r3d"));
    setup();
    R3dRecHeader end={.magic=R3D_MAGIC_END};
    memcpy(data[NEXT_FS]+fakeSize,&end,sizeof(end));
    fakeSize+=sizeof(end);
    RecoverCutOff();
    assert(g_shared.recovered==2 && fakeSize==original+sizeof(end));
    CloseInfo();
    puts("test_recovery: ok");
}
