/*
 * r3dconv — decodes a 3DS Recorder .r3d file into raw RGB24 video on stdout,
 * for ffmpeg (see tools/r3d2mp4.sh).
 *
 * Usage: r3dconv [--layout L] [--inputs] [--trim START END] [--wav out.wav] <file.r3d> [fps]
 *          (fps defaults to the file header, else 30)
 *        r3dconv --info [--layout L] [--wav out.wav] <file.r3d>  (summary only; with --wav: audio only)
 * --inputs draws the buttons pressed during the recording over the video (R3DI records, version 7;
 * codec/source/inputs.c: beside the bottom screen, or in a corner of the top one).
 * --trim keeps the part from START to END seconds (video and WAV); the output starts at 0.
 * --wav writes the recording's audio (R3DA, version 4) as a 16-bit stereo WAV
 * at the DSP rate, placed by timestamps (audio_place.h), padded with silence to
 * the length of the video. --repair first drops unfinished frames and
 * re-sequences by continuity (audio_order.h): only for recordings made before
 * the DSP cache fix (v5, 2026-11-03); on clean recordings it does harm (it
 * reordered quiet NSMB2 menu music). The WAV gets a treble cut like the
 * console's speaker path (audio_eq.h); --no-eq writes the DSP mix as recorded.
 * Output: width x height RGB24 frames at a constant rate, built from the
 * frame timestamps (a screen keeps its last picture until a new one arrives).
 * By default the layout follows what the file holds:
 *   both screens: 400 x 480, top above, bottom centred below
 *   bottom screen only: 400 x 240, centred
 *   top only:     400 x 240
 * --layout picks one (for tools/r3d2video.py; exit code 3 if the file lacks a screen it needs):
 *   both    400 x 480 as above        top     400 x 240, the top screen
 *   bottom  320 x 240, the bottom screen at its own size
 *   side    720 x 240, top on the left, bottom on the right
 * The size line "WxH fps rate" is printed to stderr before the frames (rate: frames a second as a
 * fraction for ffmpeg -r; without an fps argument, a whole number of the console's refreshes a frame).
 * Reading stops at the first record that is not plausible (an unclosed file ends in stale SD data,
 * see codec/include/r3d_format.h); a newer record type is stepped over.
 */
#include "audio_eq.h"
#include "audio_order.h"
#include "audio_place.h"
#include "voice_mix.h"
#include "codec.h"
#include "huff.h"
#include "inputs.h"
#include "r3d_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

typedef struct {
    uint32_t cols, rows, n;
    uint16_t *px;
    int seen, needKey;
    uint32_t frames, corrupt;
} Screen;

static void wav_header(FILE *w, uint32_t rate, uint32_t dataBytes)
{
    uint8_t h[44];
    const uint32_t byteRate = rate * 4u;
    memcpy(h, "RIFF", 4);
    const uint32_t riff = 36u + dataBytes;
    memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    const uint32_t fmtLen = 16;
    const uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    memcpy(h + 16, &fmtLen, 4);
    memcpy(h + 20, &pcm, 2);
    memcpy(h + 22, &ch, 2);
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byteRate, 4);
    memcpy(h + 32, &align, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &dataBytes, 4);
    fseek(w, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), w);
}

/* --trim: the samples kept, [g_keepFrom, g_keepTo) of the whole sound */
static uint64_t g_wavPos, g_keepFrom, g_keepTo = UINT64_MAX;

/* The voice (R3DV records, the whole recording's), mixed in by wav_write when the recording has one */
typedef struct { uint32_t timeUs; uint16_t n, div; int16_t pcm[VOICE_MAX_IN]; } VoiceRec;
static VoiceRec *g_voice;
static uint32_t g_voiceCount, g_voiceNext;
static VoiceMix *g_mix;

static void voice_mix_in(int16_t *pcm, uint32_t n)
{
    for (; g_voiceNext < g_voiceCount; g_voiceNext++) {
        const VoiceRec *r = &g_voice[g_voiceNext];
        if (voice_sample_at(g_mix, r->timeUs) > g_mix->at + n + 2u * VOICE_JUMP + VOICE_HOP * 4u)
            break;
        voice_add(g_mix, r->timeUs, r->pcm, r->n, r->div);
    }
    voice_run(g_mix, pcm, n);
}

/* Writes `n` stereo samples, through the treble cut when `eq` is set (filters `pcm` in place). */
static void wav_write(FILE *w, AudioEq *eq, int16_t *pcm, uint32_t n)
{
    if (eq)
        audio_eq_run(eq, pcm, n);
    if (g_mix)
        voice_mix_in(pcm, n);
    const uint64_t a = g_wavPos > g_keepFrom ? g_wavPos : g_keepFrom;
    const uint64_t b = g_wavPos + n < g_keepTo ? g_wavPos + n : g_keepTo;
    if (b > a)
        fwrite(pcm + (a - g_wavPos) * 2, 4, (size_t)(b - a), w);
    g_wavPos += n;
}

static void wav_silence(FILE *w, AudioEq *eq, uint64_t samples)
{
    int16_t buf[2048];
    while (samples)
    {
        const uint32_t n = samples > 1024 ? 1024 : (uint32_t)samples;
        memset(buf, 0, sizeof(buf));
        wav_write(w, eq, buf, n);   /* zeros too: the filter's tail continues into the silence */
        samples -= n;
    }
}

/* Left channel: step at the join / average step inside `b` (as tools analysis, 2026-11-03). */
static int harsh_join(const int16_t *a, const int16_t *b)
{
    uint64_t inner = 0;
    for (int k = 1; k < 160; k++)
        inner += (uint32_t)abs(b[2 * k] - b[2 * k - 2]);
    const double avg = inner / 159.0 + 1.0;
    return abs(b[0] - a[318]) / avg > 3.0;
}

static void put_screen(uint8_t *rgb, uint32_t outW, const Screen *s, uint32_t ox, uint32_t oy)
{
    if (!s->seen) {
        return;
    }
    for (uint32_t y = 0; y < s->rows; y++) {
        uint8_t *row = rgb + ((size_t)(oy + y) * outW + ox) * 3;
        for (uint32_t x = 0; x < s->cols; x++) {
            /* column-major, word 0 = bottom row */
            const uint16_t v = s->px[x * s->rows + (s->rows - 1 - y)];
            row[x * 3 + 0] = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
            row[x * 3 + 1] = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
            row[x * 3 + 2] = (uint8_t)((v & 0x1F) * 255 / 31);
        }
    }
}

int main(int argc, char **argv)
{
    int info = 0, argi = 1;
    const char *wavPath = NULL;
    int repair = 0;   /* --repair: drop partial frames and re-sequence (recordings before the cache fix) */
    int useEq = 1;    /* --no-eq: no treble cut */
    int micPct = VOICE_MIC_PCT, gamePct = VOICE_GAME_PCT;   /* --mic, --game: volumes, only with a voice */
    int clean = 1;    /* --no-clean: the voice without the noise filter */
    const char *layoutName = NULL;   /* --layout: both, top, bottom, side (default: what the file holds) */
    int drawInputs = 0;               /* --inputs */
    double trimFrom = 0, trimTo = -1; /* --trim, seconds */
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);   /* raw frames: no \n -> \r\n */
#endif
    for (;;) {
        if (argc > argi && strcmp(argv[argi], "--info") == 0) {
            info = 1;
            argi++;
        } else if (argc > argi + 1 && (strcmp(argv[argi], "--mic") == 0 || strcmp(argv[argi], "--game") == 0)) {
            *(argv[argi][2] == 'm' ? &micPct : &gamePct) = atoi(argv[argi + 1]);
            argi += 2;
        } else if (argc > argi && strcmp(argv[argi], "--no-clean") == 0) {
            clean = 0;
            argi++;
        } else if (argc > argi && strcmp(argv[argi], "--no-eq") == 0) {
            useEq = 0;
            argi++;
        } else if (argc > argi && strcmp(argv[argi], "--repair") == 0) {
            repair = 1;
            argi++;
        } else if (argc > argi + 1 && strcmp(argv[argi], "--layout") == 0) {
            layoutName = argv[argi + 1];
            argi += 2;
        } else if (argc > argi && strcmp(argv[argi], "--inputs") == 0) {
            drawInputs = 1;
            argi++;
        } else if (argc > argi + 2 && strcmp(argv[argi], "--trim") == 0) {
            trimFrom = atof(argv[argi + 1]);
            trimTo = atof(argv[argi + 2]);
            if (trimFrom < 0 || trimTo <= trimFrom) {
                fprintf(stderr, "--trim: START must be under END (seconds)\n");
                return 2;
            }
            argi += 3;
        } else if (argc > argi + 1 && strcmp(argv[argi], "--wav") == 0) {
            wavPath = argv[argi + 1];
            argi += 2;
        } else {
            break;
        }
    }
    if (argc <= argi) {
        fprintf(stderr, "usage: %s [--info] [--repair] [--no-eq] [--layout both|top|bottom|side] [--inputs] [--mic PCT (0: no voice)] [--game PCT] [--no-clean] [--trim START END] "
                        "[--wav out.wav] <file.r3d> [fps]\n",
                argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[argi], "rb");
    if (!f) {
        perror(argv[argi]);
        return 1;
    }
    R3dFileHeader fh;
    if (fread(&fh, 1, sizeof(fh), f) != sizeof(fh) || fh.magic != R3D_MAGIC_FILE) {
        fprintf(stderr, "not a .r3d file\n");
        return 1;
    }
    /* a closed recording's end record (its last 32 bytes): its time bounds the others (r3d_time_damaged) */
    uint32_t endUs = 0, damaged = 0, latestUs = 0;
    {
        struct {
            R3dRecHeader h;
            R3dEndInfo e;
        } end;
        /* (plain C11 fseek: the offsets are small, and a file over 2 GB on Windows still works; a file
           shorter than this fails the seek or reads the header, not an END) */
        if (fseek(f, -(long)sizeof(end), SEEK_END) == 0 &&
            fread(&end, 1, sizeof(end), f) == sizeof(end) && end.h.magic == R3D_MAGIC_END && end.h.len == sizeof(R3dEndInfo))
            endUs = end.h.timeUs;
        if (fseek(f, (long)sizeof(fh), SEEK_SET)) {
            perror(argv[argi]);
            return 1;
        }
    }
    const int fpsGiven = argc > argi + 1;
    uint32_t fps = fpsGiven ? (uint32_t)atoi(argv[argi + 1]) : (fh.version >= 3 && fh.fps ? fh.fps : 30);
    if (fps == 0 || fps > 60) {
        fps = 30;
    }
    /* Output frame k is at k * perNum / perDen us. The console captures on its screen's refreshes
       (59.83 Hz: every second one at 30 fps), so the recording's own rate is a whole number of
       refreshes a frame, not 30 a second: on a 30-a-second grid a frame repeated every ~12 s and the
       picture jerked. With no fps asked for, the grid is that refresh rate (printed as a fraction). */
    uint64_t perNum = 1000000u, perDen = fps;
    if (!fpsGiven && 60u % fps == 0u)
        perNum = (uint64_t)R3D_REFRESH_US * (60u / fps), perDen = 1;
    const int bottomOnly = fh.mode == R3D_MODE_FULL_BOTTOM;   /* 400 x 240, the bottom screen centred */
    const int both = fh.mode != R3D_MODE_FULL_TOP && !bottomOnly;
    const int hasTop = !bottomOnly, hasBottom = both || bottomOnly;
    /* where each screen goes; show* = 0: left out */
    uint32_t outW = 400, outH = both ? 480 : 240, topX = 0, topY = 0, botX = 40, botY = both ? 240 : 0;
    int showTop = hasTop, showBot = hasBottom;
    if (layoutName) {
        if (strcmp(layoutName, "both") == 0) {
            outW = 400, outH = 480, topX = 0, topY = 0, botX = 40, botY = 240, showTop = showBot = 1;
        } else if (strcmp(layoutName, "top") == 0) {
            outW = 400, outH = 240, topX = topY = 0, showTop = 1, showBot = 0;
        } else if (strcmp(layoutName, "bottom") == 0) {
            outW = 320, outH = 240, botX = botY = 0, showTop = 0, showBot = 1;
        } else if (strcmp(layoutName, "side") == 0) {
            outW = 720, outH = 240, topX = topY = 0, botX = 400, botY = 0, showTop = showBot = 1;
        } else {
            fprintf(stderr, "unknown layout '%s' (both, top, bottom, side)\n", layoutName);
            return 2;
        }
        if ((showTop && !hasTop) || (showBot && !hasBottom)) {
            fprintf(stderr, "this recording has no %s screen (layout '%s')\n", showTop && !hasTop ? "top" : "bottom", layoutName);
            return 3;
        }
    }
    fprintf(stderr, "%ux%u %u %llu/%llu\n", outW, outH, fps, (unsigned long long)(1000000u * perDen),
            (unsigned long long)perNum);   /* the size, the fps asked for, the output rate (for ffmpeg -r) */
    /* the buttons: where the overlay goes for these screens */
    InputTrack *track = malloc(sizeof(InputTrack));
    input_track_init(track);
    InputLayout inLayout;
    const InputScreens inScreens = {(int)outW, (int)outH, showTop ? (int)topX : -1, showTop ? (int)topY : -1,
                                    showBot ? (int)botX : -1, showBot ? (int)botY : -1};
    input_layout(&inLayout, &inScreens);
    if (drawInputs && !(fh.flags & R3D_FILE_INPUT))
        fprintf(stderr, "this recording has no button presses (recorded before 1.6.0, or with Record Buttons off)\n");
    const uint64_t keepFromUs = (uint64_t)(trimFrom * 1e6), keepToUs = trimTo > 0 ? (uint64_t)(trimTo * 1e6) : UINT64_MAX;
    int pastEnd = 0;   /* --trim: every frame up to END is out */

    Screen scr[2] = { { 400, 240, 400 * 240, NULL, 0, 1, 0, 0 }, { 320, 240, 320 * 240, NULL, 0, 1, 0, 0 } };
    for (int i = 0; i < 2; i++) {
        scr[i].px = calloc(scr[i].n, 2);
    }
    uint8_t *rgb = calloc((size_t)outW * outH, 3);
    uint8_t *payload = malloc(codec_xr32_max_size(400 * 240) + 64);
    uint64_t emitted = 0;
    uint32_t lastUs = 0;
    R3dRecHeader rh;

    const uint32_t audioRate = fh.version >= 4 ? fh.audioRate : 0;
    AudioPlacer ap;
    audio_placer_init(&ap, audioRate ? audioRate : R3D_AUDIO_RATE_MHZ);
    g_keepFrom = (uint64_t)(trimFrom * ap.rateMilliHz / 1000.0);
    g_keepTo = trimTo > 0 ? (uint64_t)(trimTo * ap.rateMilliHz / 1000.0) : UINT64_MAX;
    uint32_t audioFrames = 0, audioDropped = 0, audioGaps = 0, audioConcealed = 0, dspSnaps = 0, regionSwitches = 0, lastRegion = 0xFF;
    uint64_t audioSilence = 0;
    FILE *wav = NULL;
    int16_t *aPcm = NULL;          /* all audio frames (160 stereo samples each), recording order */
    uint32_t *aTime = NULL, aCount = 0, aCap = 0;
    uint8_t *aRegion = NULL;
    if (wavPath) {
        wav = fopen(wavPath, "wb");
        if (!wav) {
            perror(wavPath);
            return 1;
        }
        wav_header(wav, (ap.rateMilliHz + 500u) / 1000u, 0);
    }
    AudioEq eqState;
    audio_eq_init(&eqState, ap.rateMilliHz / 1000.0, AUDIO_EQ_FREQ_HZ, AUDIO_EQ_GAIN_DB, AUDIO_EQ_Q);
    AudioEq *eq = useEq ? &eqState : NULL;

    while (fread(&rh, 1, sizeof(rh), f) == sizeof(rh)) {
        if (rh.magic == R3D_MAGIC_PAD) {
            fseek(f, rh.len, SEEK_CUR);
            continue;
        }
        if (rh.magic != R3D_MAGIC_END && rh.magic != R3D_MAGIC_DSPMEM && r3d_time_damaged(rh.timeUs, latestUs, endUs)) {
            if (damaged++ == 0)
                fprintf(stderr, "a record at %.1f s, after %.1f s and past the end: damaged, kept at the time before\n",
                        rh.timeUs / 1e6, latestUs / 1e6);
            const int frame = rh.magic == R3D_MAGIC_FRAME || rh.magic == R3D_MAGIC_XFRAME || rh.magic == R3D_MAGIC_YFRAME ||
                              rh.magic == R3D_MAGIC_HFRAME || rh.magic == R3D_MAGIC_DFRAME || rh.magic == R3D_MAGIC_QFRAME || rh.magic == R3D_MAGIC_CFRAME;
            if (!frame && r3d_skippable(rh.magic, rh.len)) {
                fseek(f, rh.len, SEEK_CUR);   /* sound, voice, buttons: left out */
                continue;
            }
            rh.timeUs = latestUs;   /* a frame stays: the next ones change its picture */
        }
        if (rh.magic != R3D_MAGIC_END && rh.magic != R3D_MAGIC_DSPMEM && rh.timeUs > latestUs)
            latestUs = rh.timeUs;
        const int ending = rh.magic == R3D_MAGIC_END;
        if (ending) {   /* the last record of a closed recording */
            R3dEndInfo end;
            if (rh.len == sizeof(end) && fread(&end, 1, sizeof(end), f) == sizeof(end))
                fprintf(stderr, "end: %.1f s, frames %u + %u, dropped %u\n", rh.timeUs / 1e6,
                        (unsigned)end.framesTop, (unsigned)end.framesBottom, (unsigned)end.dropped);
            else break;
            /* A closed stream can end after the last picture (audio or
               inputs). Keep that picture through the tail, as on web.
               Do not extend output on an implausible end marker. */
            if (!lastUs || rh.timeUs <= lastUs ||
                (rh.timeUs > latestUs && rh.timeUs - latestUs > R3D_TIME_JUMP_US)) break;
        }
        if (rh.magic == R3D_MAGIC_DSPMEM) {
            dspSnaps++;
            fseek(f, rh.len, SEEK_CUR);
            continue;
        }
        if (rh.magic == R3D_MAGIC_INPUT) {
            if (rh.len > R3D_SKIP_MAX || (rh.len & 15) || fread(payload, 1, rh.len, f) != rh.len)
                break;
            input_track_add(track, &rh, payload, rh.len);
            continue;
        }
        if (rh.magic == R3D_MAGIC_VOICE) {
            if (rh.len > R3D_SKIP_MAX || (rh.len & 15) || rh.len > VOICE_MAX_IN * 2u || rh.cols * 2u > rh.len ||
                fread(payload, 1, rh.len, f) != rh.len)
                break;
            if ((g_voiceCount & 4095u) == 0) {
                g_voice = realloc(g_voice, (g_voiceCount + 4096u) * sizeof(VoiceRec));
                if (!g_voice) {
                    fprintf(stderr, "out of memory\n");
                    return 1;
                }
            }
            VoiceRec *r = &g_voice[g_voiceCount++];
            r->timeUs = rh.timeUs;
            r->n = rh.cols;
            r->div = (uint16_t)(rh.srcFormat + 1u);
            memcpy(r->pcm, payload, rh.cols * 2u);
            continue;
        }
        if (rh.magic == R3D_MAGIC_AUDIO) {
            const uint32_t bytes = (uint32_t)rh.cols * 4u;
            if (rh.len < bytes || rh.len > 4096 || fread(payload, 1, rh.len, f) != rh.len)
                break;   /* samples, then an optional R3dAudioTrailer */
            if (rh.len >= bytes + sizeof(R3dAudioTrailer)) {
                const R3dAudioTrailer *tr = (const R3dAudioTrailer *)(payload + bytes);
                if (tr->flags & R3D_AUDIO_RAW)
                    continue;   /* audio_debug recording: raw reads, see tools/dspraw.py */
            }
            audioFrames++;
            if (lastRegion != 0xFF && rh.srcFormat == lastRegion)
                regionSwitches++;   /* counts frames from the same region twice in a row */
            lastRegion = rh.srcFormat;
            if (rh.cols != 160)
                continue;
            if (aCount == aCap) {
                aCap = aCap ? aCap * 2 : 4096;
                aPcm = realloc(aPcm, (size_t)aCap * 160 * 2 * sizeof(int16_t));
                aTime = realloc(aTime, (size_t)aCap * sizeof(uint32_t));
                aRegion = realloc(aRegion, aCap);
                if (!aPcm || !aTime || !aRegion) {
                    fprintf(stderr, "out of memory\n");
                    return 1;
                }
            }
            memcpy(aPcm + (size_t)aCount * 320, payload, 640);
            aRegion[aCount] = rh.srcFormat;
            aTime[aCount++] = rh.timeUs;
            continue;
        }
        const int delta = rh.magic == R3D_MAGIC_XFRAME || rh.magic == R3D_MAGIC_YFRAME || rh.magic == R3D_MAGIC_HFRAME ||
                          rh.magic == R3D_MAGIC_DFRAME || rh.magic == R3D_MAGIC_QFRAME || rh.magic == R3D_MAGIC_CFRAME;
        const uint32_t sc = rh.screen & 0x3F;
        if (!ending && rh.magic != R3D_MAGIC_FRAME && !delta && r3d_skippable(rh.magic, rh.len)) {
            fseek(f, rh.len, SEEK_CUR);   /* a newer record type */
            continue;
        }
        if (!ending && ((rh.magic != R3D_MAGIC_FRAME && !delta) || sc > 1 || rh.len > codec_xr32_max_size(400 * 240) + 16)) {
            break;   /* end of valid data */
        }
        const uint32_t stored = delta ? ((rh.len + 15) & ~15u) : rh.len;
        if (!ending && fread(payload, 1, stored, f) != stored) {
            break;
        }
        Screen *s = ending ? NULL : &scr[sc];
        if (!ending && rh.cols != s->cols) {
            continue;   /* half-res bench recordings are not supported here */
        }

        /* Emit up to each new picture and once at a verified end. */
        if (!info) {
            while ((uint64_t)emitted * perNum / perDen < rh.timeUs) {
                const uint64_t t = (uint64_t)emitted * perNum / perDen;
                const InputState *in = input_track_at(track, (uint32_t)t);
                emitted++;
                if (t < keepFromUs)
                    continue;
                if (t >= keepToUs) {
                    pastEnd = 1;
                    break;
                }
                memset(rgb, 0, (size_t)outW * outH * 3);
                if (showTop) {
                    put_screen(rgb, outW, &scr[0], topX, topY);
                }
                if (showBot) {
                    put_screen(rgb, outW, &scr[1], botX, botY);
                }
                if (drawInputs)
                    input_draw_rgb24(rgb, (int)outW, (int)outH, &inLayout, in);
                fwrite(rgb, 1, (size_t)outW * outH * 3, stdout);
            }
            if (pastEnd)
                break;
        }
        if (rh.timeUs > lastUs) lastUs = rh.timeUs;
        if (rh.magic == R3D_MAGIC_END) break;

        const int key = (rh.screen & R3D_SCREEN_KEY) != 0;
        int bad = 0;
        if (rh.magic == R3D_MAGIC_FRAME) {
            memcpy(s->px, payload, s->n * 2);
        } else if (!key && s->needKey) {
            continue;   /* waiting for a keyframe after a damaged frame */
        } else if (rh.magic == R3D_MAGIC_DFRAME) {
            bad = key || codec_d420_apply(payload, rh.len, s->px, s->cols);
        } else if (rh.magic == R3D_MAGIC_YFRAME) {
            bad = codec_xr32_decode(payload, rh.len, s->px, s->n, key);
        } else if (rh.magic == R3D_MAGIC_QFRAME) {
            bad = codec_q565_decode(payload, rh.len, s->px, s->n);
        } else if (rh.magic == R3D_MAGIC_CFRAME) {
            bad = codec_c420_decode(payload, rh.len, s->px, (uint32_t)(s->n / 240), 240);
        } else if (rh.magic == R3D_MAGIC_HFRAME) {
            static HuffTables tables;
            bad = huff_xr32_decode(payload, rh.len, s->px, s->n, key, &tables);
        } else {
            bad = codec_xrle_decode(payload, rh.len, s->px, s->n, key);
        }
        if (bad) {
            s->corrupt++;
            s->needKey = 1;
            continue;
        }
        s->needKey = 0;
        s->seen = 1;
        s->frames++;
    }
    fclose(f);

    static VoiceMix mix;
    if ((fh.flags & R3D_FILE_VOICE) && micPct > 0) {   /* --mic 0: the voice left out, the game's sound as recorded */
        voice_init(&mix, ap.rateMilliHz, 0, micPct, gamePct, clean);
        g_mix = &mix;
        fprintf(stderr, "voice: %u records, microphone %d%%, game %d%%, noise filter %s\n", g_voiceCount, micPct, gamePct, clean ? "on" : "off");
    }

    /* audio: drop unfinished frames, playback order, then the timeline */
    uint32_t partial = 0;
    if (aCount && repair) {
        uint8_t *keep = malloc(aCount);
        partial = audio_mark_partial(aPcm, aRegion, aCount, 160, keep);
        uint32_t o = 0;
        for (uint32_t i = 0; i < aCount; i++) {
            if (!keep[i])
                continue;
            memmove(aPcm + (size_t)o * 320, aPcm + (size_t)i * 320, 640);
            aTime[o] = aTime[i];
            aRegion[o] = aRegion[i];
            o++;
        }
        aCount = o;
        free(keep);
    }
    uint32_t *order = aCount ? malloc((size_t)aCount * sizeof(uint32_t)) : NULL;
    uint32_t placed = aCount;
    if (repair && aCount)
        placed = audio_order(aPcm, aCount, 160, order);
    else
        for (uint32_t i = 0; i < aCount; i++)
            order[i] = i;
    uint32_t reordered = 0, joins = 0, harshIn = 0, harshOut = 0;
    for (uint32_t i = 1; i < aCount; i++) {
        if (aTime[i] - aTime[i - 1] < 20000) {
            joins++;
            harshIn += harsh_join(aPcm + (size_t)(i - 1) * 320, aPcm + (size_t)i * 320);
        }
    }
    for (uint32_t i = 1; i < placed; i++) {
        const uint32_t a = order[i - 1], b = order[i];
        if ((int64_t)aTime[b] - (int64_t)aTime[a] < 20000)
            harshOut += harsh_join(aPcm + (size_t)a * 320, aPcm + (size_t)b * 320);
    }
    const int trace = getenv("R3DCONV_TRACE") != NULL;   /* placement events on stderr */
    int16_t fill[AUDIO_CONCEAL_MAX * 320];
    int64_t lastWritten = -1;
    for (uint32_t i = 0; i < placed; i++) {
        if (i && order[i] < order[i - 1]) {
            reordered++;
            if (trace)
                fprintf(stderr, "trace %.3f reorder\n", aTime[order[i]] / 1e6);
        }
        const int harsh = lastWritten >= 0 &&
                          audio_join_harsh(aPcm + (size_t)lastWritten * 320, aPcm + (size_t)order[i] * 320, 160);
        const int64_t silence = audio_place(&ap, aTime[order[i]], 160, harsh);
        if (silence < 0) {
            audioDropped++;
            if (trace)
                fprintf(stderr, "trace %.3f drop\n", aTime[order[i]] / 1e6);
            continue;
        }
        if (silence > 0) {
            if (trace)
                fprintf(stderr, "trace %.3f silence %.1f ms\n", aTime[order[i]] / 1e6, silence * 1e6 / ap.rateMilliHz);
            audioGaps++;
            audioSilence += (uint64_t)silence;
        }
        if (ap.conceal) {
            if (trace)
                fprintf(stderr, "trace %.3f conceal %u\n", aTime[order[i]] / 1e6, ap.conceal);
            audioConcealed += ap.conceal;
        }
        if (wav) {
            uint32_t t = 0;   /* soft edges around silence (audio_place.h) */
            if (silence > 0 && lastWritten >= 0) {
                int16_t tail[320];
                t = audio_tail(aPcm + (size_t)lastWritten * 320, 160, (uint64_t)silence, tail);
                wav_write(wav, eq, tail, t);
            }
            wav_silence(wav, eq, (uint64_t)silence - t);
            if (ap.conceal) {
                const int16_t *next = aPcm + (size_t)order[i] * 320;
                audio_conceal(lastWritten >= 0 ? aPcm + (size_t)lastWritten * 320 : next, next, 160, ap.conceal, fill);
                wav_write(wav, eq, fill, ap.conceal * 160);
            }
            int16_t frame[320];   /* a copy: aPcm stays unfiltered for the next join and fill */
            memcpy(frame, aPcm + (size_t)order[i] * 320, sizeof(frame));
            if (silence > 0)
                audio_fade_in(frame, 160);
            wav_write(wav, eq, frame, 160);
        }
        lastWritten = order[i];
    }

    fprintf(stderr, "%.1f s, top %u frames, bottom %u frames, damaged %u/%u, output %llu frames at %u fps\n",
            lastUs / 1e6, scr[0].frames, scr[1].frames, scr[0].corrupt, scr[1].corrupt,
            (unsigned long long)emitted, fps);
    if (damaged)
        fprintf(stderr, "%u records at a time that cannot be (damaged), kept at the time before\n", damaged);
    if (audioFrames || dspSnaps || audioRate) {
        fprintf(stderr, "audio: %u frames (%.1f s), %u partial, %u reordered, %u duplicates, %u silent gaps (%.1f s), %u dropped, "
                        "%u same-region repeats, %u lost frames filled in, %u DSP snapshots\n",
                audioFrames, audioFrames * 160.0 * 1000.0 / ap.rateMilliHz, partial, reordered, aCount - placed, audioGaps,
                audioSilence * 1000.0 / ap.rateMilliHz, audioDropped, regionSwitches, audioConcealed, dspSnaps);
        if (ap.minLagSamples <= ap.maxLagSamples)
            fprintf(stderr, "audio vs timestamps: %+.1f .. %+.1f ms (negative = audio earlier)\n",
                    ap.minLagSamples * 1e6 / ap.rateMilliHz, ap.maxLagSamples * 1e6 / ap.rateMilliHz);
        if (joins && repair)
            fprintf(stderr, "audio joins: harsh %.1f%% as recorded, %.1f%% after reordering (inside frames ~5%%)\n",
                    100.0 * harshIn / joins, 100.0 * harshOut / joins);
        else if (joins)
            fprintf(stderr, "audio joins: harsh %.1f%% as recorded (inside frames ~5%%)\n", 100.0 * harshIn / joins);
    }
    if (wav) {
        wav_silence(wav, eq, audio_pad_to(&ap, pastEnd ? (uint32_t)(keepToUs + 1000000u) : lastUs));
        const long end = ftell(wav);
        wav_header(wav, (ap.rateMilliHz + 500u) / 1000u, (uint32_t)(end - 44));
        fclose(wav);
    }
    free(track);
    free(order);
    free(aPcm);
    free(aTime);
    free(aRegion);
    return 0;
}
