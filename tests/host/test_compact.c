/* Reproduce the plugin's page budget and transitions with real RGB565 frames. */
#include "../../sysmod/source/compact.h"
#include "../../sysmod/source/plgring.h"
#include "codec.h"
#include "../../sysmod/source/guard214.h"
#include "../../sysmod/source/rc215.h"
#include "../../sysmod/source/rc216.h"
#include "../../sysmod/source/rc217.h"
#include "../../sysmod/source/rc218.h"
#include "../../sysmod/source/map_delta.h"
#include "../../sysmod/source/map_pace.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

enum { W = 320, H = 240, N = W * H };
static uint16_t pixels[N], prev[N], decoded[N];
static uint32_t samples[CODEC_SAMPLES(W, H)];
static uint8_t out[N * 3];

static int column(uint16_t *dst, const uint8_t *src, uint32_t fmt, uint32_t rows)
{
    assert(rows==240 && fmt==1);
    memcpy(dst,src,480);
    return 1;
}

static void test_sparse(void)
{
    static uint8_t src[320*720], expected[3*N];
    static uint16_t a[N], b[N];
    uint32_t rng=1;
    for (unsigned k=0;k<80;k++) {
        for (unsigned i=0;i<N;i++) {
            rng=rng*1664525u+1013904223u;
            if ((k==1 && i==N-1) || (k>=3 && (k%5==0 || rng%2000<k)))
                memcpy(src+i/240*720+i%240*2,&rng,2);
        }
        uint32_t equal=0;
        size_t n=codec_xr32_encode_conv(a,src,W,H,720,1,column,0,expected);
        size_t m=codec_xr32_sparse_bottom(b,src,720,1,column,out,&equal);
        assert(n && n==m && !memcmp(expected,out,n) && !memcmp(a,b,sizeof(a)));
        if (k<3) assert(equal==(k==1?319:320));
    }
    SparseTrial t={0};
    for (int i=0;i<48;i++) {
        unsigned mode=sparse_mode(&t);
        sparse_measure(&t,mode,4,320*mode,100+mode);
    }
    assert(t.disabled && t.full==24);
    MapPace s={.baseline=30};
    play_speed(&s,1,24,false,0);
    assert(!s.protect);
    play_speed(&s,2,26,false,0);
    assert(s.protect);
    play_speed(&s,3,30,false,0);
    play_speed(&s,4,30,false,0);
    assert(!s.protect);
    assert(map_cap(256,350,32,76800,false)==128 && map_cap(256,350,32,4,false)==256);
    assert(map_cap(96,460,32,76800,true)==96 && map_cap(256,120,0,76800,true)==176);
    assert(map_shift(96,40,200)==16 && !map_shift(96,55,200) && !map_shift(96,40,128));
}

static void test_map_delta(void)
{
    _Alignas(4) static uint8_t ref[2*MAP_BYTES], frame[MAP_BYTES], packed[MAP_BYTES+16];
    static uint16_t want[MAP_BYTES], got[MAP_BYTES];
    MapDelta m={0};
    uint32_t seed=5;
    for (unsigned k=0;k<120;++k) {
        for (unsigned i=0;i<MAP_BYTES;i+=4) {
            seed=seed*1664525u+1013904223u;
            if (!k || k==62 || (k==2 && i==MAP_BYTES-4) || (k>2 && seed%10<4))
                memcpy(frame+i,&seed,4);
        }
        memcpy(map_target(&m,ref),frame,MAP_BYTES);
        memset(packed+MAP_BYTES,0xaa,16);
        bool key=false;
        uint32_t magic=0;
        unsigned n=map_store(&m,ref,packed,&magic,&key);
        assert(n<=MAP_BYTES && !(n&15));
        for (unsigned i=0;i<16;i++) assert(packed[MAP_BYTES+i]==0xaa);
        if (k==0 || k==30 || k==60 || k==62) assert(key);
        if (k==1) assert(n==2400);
        if (k==2) assert(n==2416);
        assert(!codec_c420_decode(frame,sizeof(frame),want,320,240));
        if (key) {
            assert(magic==R3D_MAGIC_CFRAME && n==MAP_BYTES);
            assert(!codec_c420_decode(packed,n,got,320,240));
        } else {
            assert(magic==R3D_MAGIC_DFRAME && r3d_skippable(magic,n));
            assert(!codec_d420_apply(packed,n,got,320));
        }
        assert(!memcmp(want,got,sizeof(got)));
    }
    assert(m.patches>100 && m.rejected && m.saved);
    memset(packed,0,sizeof(packed));
    assert(codec_d420_apply(packed,2400,got,400));
    assert(codec_d420_apply(packed,2399,got,320));
    assert(codec_d420_apply(packed,2416,got,320));
    packed[0]=1;
    assert(codec_d420_apply(packed,2400,got,320));
    packed[2415]=1;
    assert(codec_d420_apply(packed,2416,got,320));
    for(int k=0;k<3;k++) map_cost(&m,5000,false);
    assert(m.breaks==1 && !m.chain && m.bypass==60);

}

static void test_play(void)
{
    MapPace s = {.baseline=59};
    play_speed(&s,2,49,true,0);
    assert(!s.protect);
    play_speed(&s,3,44,true,0);
    assert(s.protect && s.firstGuard==3 && s.transitions==1);
    assert(play_take(&s,66852,20,256,0,0,true));
    play_speed(&s,4,56,true,0);
    play_speed(&s,5,58,true,0);
    assert(s.protect);
    play_speed(&s,6,59,true,0);
    assert(!s.protect && s.transitions==2);
    for (unsigned k=0; k<2; ++k) {
        s=(MapPace){.baseline=30, .protect=k};
        unsigned n=0, last=0;
        for (unsigned i=1; i<=300; ++i) {
            unsigned t=i*33426 + (i%3)*1500;
            if (play_take(&s,t-last,20,176,0,0,false)) {
                ++n;
                last=t;
            }
        }
        assert(n==(k ? 100u : 150u));
    }
    play_speed(&s,7,24,false,6);
    assert(!s.protect);
    assert(!play_take(&s,66852,20,256,0,20,false));
    assert(play_take(&s,100278,20,256,0,20,false));
    assert(!play_take(&s,100278,70,64,0,0,false));
    assert(play_take(&s,133704,40,64,0,0,false));
    assert(!play_take(&s,500000,85,64,0,0,false));
    assert(play_take(&s,66852,20,256,0,0,false));
    s=(MapPace){0};
    for (int i=1; i<8; ++i) play_speed(&s,i,25,false,0);
    assert(!s.protect && !s.transitions);
}

static void test_guard214(void)
{
    PlayBudget b = {0};
    play_budget(&b,28,0,true);
    assert(!b.half);
    play_budget(&b,28,2,true);
    assert(b.half);
    assert(hold_sample(&b,6,true) && hold_sample(&b,8,true));
    assert(!hold_sample(&b,10,true) && !hold_sample(&b,1,true));
    assert(b.held==2);
    unsigned n=0, last=0;
    for (unsigned i=1; i<=300; ++i) {
        unsigned t=i*33426 + (i%3)*1500;
        unsigned gap=t-last;
        if (gap>=57000 && play_extra(&b,t,gap,0)) {
            b.alternate=gap<90000;
            ++n;
            last=t;
        }
    }
    assert(n==120);
    play_budget(&b,30,0,true);
    assert(b.half);
    play_budget(&b,29,2,true);
    assert(!b.half);
    play_budget(&b,26,1,false);
    assert(!b.half);
    assert(!play_extra(&b,500000,100278,20));
    assert(play_extra(&b,500000,133704,20));
    b.inputUntil=600000;
    assert(play_extra(&b,500000,100278,20));
    assert(!play_room(&b,133704,390,4,1,0));
    assert(!play_room(&b,66852,305,40,1,0));
    assert(play_room(&b,133704,305,40,1,0));
    assert(!play_room(&b,66852,128,10,2,0));
    assert(play_room(&b,66852,128,10,1,0));
    for (unsigned fill=0;fill<=768;++fill)
        for (unsigned top=0;top<=2;++top)
            for (unsigned bot=0;bot<=2;++bot)
                if (play_room(&b,150000,fill,45,top,bot))
                    assert(fill+94*top+76*bot+298<768);
    assert(!idle_defer(20,101000,true,false));
    assert(idle_defer(8,101000,true,true));
    assert(!idle_defer(8,140000,true,true));
    assert(!idle_defer(1,110000,false,false));
    assert(idle_defer(2,110000,false,false) && !idle_defer(2,160000,false,false));
    SoundWatch w={0};
    for (unsigned i=0; i<64; ++i) { sound_late(&w,5000); sound_quick(&w); }
    assert(w.quick==8 && w.slow==64 && !w.burst);
    uint32_t pcm[160]={0};
    pcm[159]=0xfffc0004;
    assert(sound_low(pcm,160));
    pcm[0]=0x80000000;
    assert(!sound_low(pcm,160));
    static uint8_t rgb[288000], full[96000];
    assert(!tiled_bgr(rgb,0));
    for (unsigned cols=320;cols<=400;cols+=80) {
        unsigned size=cols*720;
        for (unsigned v=0; v<9; ++v) {
            for (unsigned i=0;i<size;i+=3) {
                rgb[i]=(v&1)?255:0;
                rgb[i+1]=(v&2)?255:0;
                rgb[i+2]=(v&4)?255:0;
            }
            if (v==8) {
                for (unsigned i=0;i<size;i++)
                    rgb[i]=(uint8_t)((i%6)*39+((i/720)%2)*17);
            }
            assert(tiled_bgr(rgb,size));
            uint32_t block;
            assert(codec_c420_encode_888(rgb,2,2,720,3,(uint8_t*)&block)==4);
            assert(codec_c420_encode_888(rgb,cols,240,720,3,full)==cols*240);
            for(unsigned j=0;j<cols*240;j+=4) assert(!memcmp(full+j,&block,4));
            unsigned points[]={0,1,10,16,720,size/2+31,size-1};
            for(unsigned j=0;j<sizeof(points)/sizeof(points[0]);++j) {
                rgb[points[j]]^=1;
                assert(!tiled_bgr(rgb,size));
                rgb[points[j]]^=1;
            }
        }
    }
}

static void test_admission(void)
{
    assert(plugin_target(512,128,4096)==32);
    assert(plugin_target(191,128,4096)==16);
    assert(plugin_target(512,128,64)==32);
    assert(plugin_target(UINT32_MAX,128,4096)==16);
    assert(plugin_target(63,128,4096)==16);
    assert(pending_age(42,UINT32_MAX-57)==100);
    assert(pending_age(100,101)==0);
    CaptureBudget b={0};
    for(unsigned sc=0;sc<2;sc++) {
        assert(!defer_capture(&b,100000,0,sc,9,200000));
        assert(!defer_capture(&b,200000,33000,sc,2,40000));
    }
    assert(!defer_capture(&b,300000,33000,0,3,85000));
    assert(defer_capture(&b,300000,33000,1,3,85000));
    assert(defer_capture(&b,300000,33000,0,5,140000));
    assert(!defer_capture(&b,300000,125000,0,5,140000));
    b=(CaptureBudget){.metro=true};
    assert(defer_capture(&b,400000,33000,0,3,80000));
    assert(defer_capture(&b,410000,100000,1,0,0));
    assert(!defer_capture(&b,700000,33000,1,0,0));
    assert(defer_capture(&b,800000,140000,1,2,50000));
    assert(!defer_capture(&b,900000,190000,1,4,200000));
    assert(b.peakUs==200000 && b.deferred[0]==1 && b.deferred[1]==2);
}

int main(void)
{
    CardBurst burst = {0};
    burst_poll(&burst, 100000, 80, false);
    burst_poll(&burst, 140000, 120, true);
    assert(!burst.bursts && !burst.until);
    burst_poll(&burst, 220000, 80, false);
    assert(burst.bursts == 1 && burst.until == 460000);
    assert(burst_bottom(&burst, 225000, 100000, false));
    assert(!burst_bottom(&burst, 225000, 100000, true));
    assert(!burst_bottom(&burst, 225000, 180000, false));
    assert(!burst_bottom(&burst, 460000, 66000, false));
    assert(!burst_top(&burst,true,531,0,0,66000));
    assert(burst_top(&burst,true,530,0,0,33000));
    assert(!burst_top(&burst,true,380,0,1,66000));
    assert(!burst_top(&burst,false,384,1,0,66000));
    assert(!burst_top(&burst,false,384,0,0,33000));
    assert(burst_top(&burst,false,384,0,0,66000));
    assert(burst.restored==1 && burst.skipped==2 && burst.yielded==1);
    burst_poll(&burst, 250000, 110, true);
    burst_poll(&burst, 800000, 80, true);
    assert(burst.bursts==1 && burst.until==460000);
    for (unsigned rate=128;rate<=256;rate++) {
        unsigned next=primary_recover(rate,240,143,160,29,0,false);
        assert(next>=rate && next<=256 && next-rate<=32);
        assert(primary_recover(rate,241,0,256,0,0,false)==rate);
        assert(primary_recover(rate,0,144,256,0,0,false)==rate);
        assert(primary_recover(rate,0,0,256,30,0,false)==rate);
        assert(primary_recover(rate,0,0,256,0,1,false)==rate);
        assert(primary_recover(rate,0,0,256,0,0,true)==rate);
    }
    assert(replay_yield(2,0,100000,false) && !replay_yield(2,0,100000,true));
    assert(!replay_yield(1,0,60000,false) && !replay_yield(2,1,150000,false));
    assert(!map_relief(2,70000,false) && map_relief(3,100000,false));
    assert(!map_relief(4,100000,true) && !map_relief(4,125000,false));
    for (unsigned i=0;i<32;i++)
        assert(parallel_marker(i&1,i&2,(i&4)?8388608:786432,i&8,i&16)==(i==21));
    test_admission();
    assert(!poll_overrun(20100,20000) && poll_overrun(32000,20000));
    assert(!poll_overrun(13300,2000) && poll_overrun(50000,20000));
    assert(replay_two_top(2044*1024,568*1024,304*1024,768*1024,256*656));
    assert(!replay_two_top(1975*1024,568*1024,304*1024,768*1024,256*656));
    assert(quiet_cap(244,3,12,false)==160 && quiet_cap(244,3,12,true)==244);
    assert(quiet_cap(120,4,20,false)==120 && quiet_cap(244,2,24,false)==244);
    assert(quiet_cap(244,3,0,false)==244);
    assert(metro_gain(89,83,1,4) && !metro_gain(88,89,0,5));
    static unsigned char a216[76800], b216[76800];
    assert(!replay_repeat(a216,b216,76800,70000,false));
    assert(!replay_repeat(a216,b216,76800,220000,true));
    assert(replay_repeat(a216,b216,76800,80000,true));
    b216[76799]=1;
    assert(!replay_repeat(a216,b216,76800,80000,true));
    Guard216 guard={0};
    card_stall(&guard,100000,54,404);
    assert(!guard.until);
    card_stall(&guard,120000,60,300);
    assert(!card_defer(&guard,140000,0,500,1,1,false));
    assert(card_defer(&guard,140000,60000,250,1,0,true));
    assert(!card_defer(&guard,140000,95000,120,0,0,false));
    assert(!card_defer(&guard,450000,60000,500,1,1,false));
    test_guard214();
    test_play();
    test_map_delta();
    test_sparse();
    const uint32_t dual = (2044u-568u-456u)*1024u;
    assert(compact_budget(dual,656,true,PLG_RING_BYTES,COMPACT_BGR_QUEUE));
    assert(!compact_budget(dual-4096,656,true,PLG_RING_BYTES,COMPACT_BGR_QUEUE));
    assert(!compact_fits(dual,656,true,PLG_RING_BYTES));
    assert(compact_step(49,true,0,0)==0 && compact_step(49,true,20,0)==12);
    assert(compact_step(20,false,0,24)==-24 && compact_step(20,false,10,24)==-12);
    assert(compact_step(90,false,0,0)==48 && compact_step(66,false,0,0)==24);
    const uint32_t left = (2044u - 564u - 304u) * 1024u;
    assert(2u*((400u*720u+4095u)&~4095u)==568u*1024u);
    assert(compact_fits(left-4096u,656,true,PLG_RING_BYTES));
    assert(!compact_fits(left-4096u,656,true,PLG_RING_BYTES+128u*1024u));
    assert(compact_fits(left, 656, true, PLG_RING_BYTES));
    assert(!compact_fits(left - 12u * 1024u, 656, true, PLG_RING_BYTES));
    assert(!compact_fits(0, 656, false, PLG_RING_BYTES));
    assert(compact_fits(left - 152u * 1024u, 656, false, PLG_RING_BYTES));
    assert(compact_cap(31, 200)==256 && compact_cap(32,36)==192);
    assert(compact_cap(40, 48)==128 && compact_cap(52,60)==64);
    assert(!compact_settled(30000,2,true,false));
    assert(!compact_settled(30000,2,false,true));
    assert(!compact_settled(50000,1,false,false));
    assert(compact_settled(35000,2,false,false));
    assert(stream_end(2000,1000,800,1999)==2000);
    assert(stream_end(2000,1000,800,2010)==2010);
    assert(stream_end(2000,2011,2012,2010)==2012);
    static uint8_t bgr[320*724];
    assert(compact_sample565(samples,bgr,724,true)==100);
    for (unsigned x=0; x<320; x++)
        for (unsigned y=0; y<240; y++) {
            uint8_t *p=bgr+724*x+3*y;
            p[0]=7; p[1]=3; p[2]=7;
        }
    assert(compact_sample565(samples,bgr,724,false)==0);
    for (unsigned x=0; x<160; x++)
        for (unsigned y=0; y<240; y++) bgr[724*x+3*y+1]=4;
    assert(compact_sample565(samples,bgr,724,false)==50);
    Compact menu = {0};
    assert(!compact_bgr(&menu,false,0,false,false));
    assert(!compact_bgr(&menu,false,0,false,false));
    assert(!compact_bgr(&menu,false,0,true,false));
    assert(compact_bgr(&menu,false,0,false,false));
    assert(menu.first==4 && menu.waitKey==1);
    assert(compact_restore(64,256,31,0,3,0)==160);
    assert(compact_restore(64,256,31,0,3,1)==96);
    assert(compact_restore(64,256,38,10,3,0)==64);
    assert(compact_restore(192,64,85,91,3,0)==64);
    assert(compact_restore(224,256,17,0,3,0)==256);
    Compact fight={0};
    for (unsigned i=0; i<5; ++i)
        assert(!compact_delta(&fight,false,1,i%2,true));
    assert(!compact_key_blocked(&fight,340*1024,768*1024));
    assert(compact_key_blocked(&fight,360*1024,768*1024));
    assert(compact_delta(&fight,false,1,false,true));
    assert(!compact_delta(&fight,true,1,true,false));
    assert(!compact_delta(&fight,false,88,false,false));
    assert(!fight.calm && !fight.quiet);
    assert(!compact_bgr(&menu,true,90,false,false));
    Compact c = {0};
    unsigned run = 0;
    for (unsigned i=0; i<240; i++) {
        if (i==38) memset(pixels, 0xff, sizeof(pixels));
        pixels[(i*857)%N] ^= 0xffff;
        unsigned change = codec_sample_changed(samples,(uint8_t*)pixels,W,H,480,2,!i);
        bool delta = i && compact_delta(&c,run!=0,change,i==88,i==1);
        if (i==38 || i==88 || i==1) assert(!delta);
        if (delta) {
            bool key = run % 60 == 0;
            size_t len = codec_xr32_encode_strided_v(prev,(uint8_t*)pixels,W,H,480,1,key,1,out);
            assert(len && len<=codec_xr32_max_size(N));
            if (!run) memset(decoded,0x55,sizeof(decoded));
            assert(!codec_xr32_decode(out,len,decoded,N,key));
            assert(!memcmp(pixels,decoded,sizeof(pixels)));
            compact_result(&c,(unsigned)len,key);
            run++;
        } else {
            assert(codec_c420_encode((uint8_t*)pixels,W,H,480,out)==N);
            assert(!codec_c420_decode(out,N,decoded,W,H));
            run=0;
        }
    }
    assert(c.keys>=4 && c.frames>210 && c.bytes < N*20);
    compact_result(&c,N,false);
    assert(c.rejected==1);
    for (int i=0;i<30;i++) assert(!compact_delta(&c,false,0,false,false));
    puts("test_compact: ok");
}
