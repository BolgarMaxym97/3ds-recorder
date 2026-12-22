#ifndef R3D_FORMAT_H
#define R3D_FORMAT_H
/*
 * .r3d recording format (shared by the recorder sysmodule, the bench plugin
 * and the host tools). Little-endian, every record 16-byte aligned.
 *
 *   FileHeader (32 bytes)
 *   records: RecHeader (16 bytes) + payload (padded to 16 for delta frames)
 *     R3DF  raw RGB565 frame
 *     R3DX  XOR-RLE frame            (screen byte bit 6 = keyframe)
 *     R3DY  XR32 frame (pixel pairs) (screen byte bit 6 = keyframe)
 *     R3DQ  Q565 frame: the picture on its own (version 5, codec.h; always a keyframe, bit 6 set)
 *     R3DC  C420 frame: the picture on its own at half the bytes, lossy like 4:2:0 video (version 6,
 *           codec.h; always a keyframe, bit 6 set; len = cols * 240)
 *     R3DH  XR32 frame with a Huffman stage over its bytes (version 5, codec/include/huff.h;
 *           screen byte bit 6 = keyframe)
 *     R3DP  padding: skip `len` bytes (ring buffer wrap)
 *     R3DA  audio frame (version 4): `cols` stereo PCM16 samples (L R L R ...) at
 *           the header's audioRate, timeUs = when the recorder saw it; silence is
 *           not stored (a gap in time = silence). screen = R3D_STREAM_AUDIO,
 *           srcFormat = DSP region the frame was read from (diagnostics). When
 *           len > cols * 4, an R3dAudioTrailer follows the samples.
 *     R3DM  DSP shared memory snapshot (version 4, diagnostics): `len` bytes,
 *           both DSP regions (2 x 0x8000), screen = R3D_STREAM_DSPMEM.
 *     R3DI  button presses (version 7): `cols` R3dInputSample (8 bytes each), screen =
 *           R3D_STREAM_INPUT, len padded to 16. A sample is the state from timeUs + dtMs on,
 *           until the next one; written when the state changes.
 *     R3DV  the microphone (since 2.1, still version 7: older readers step over it): `cols` mono
 *           PCM16 samples (a multiple of 256) at R3D_AUDIO_RATE_MHZ / (srcFormat + 1), timeUs = the first one's time,
 *           screen = R3D_STREAM_VOICE. In the file it is 80 ms ahead of the R3DA records, so that a
 *           reader mixes as it reads (tools/r3dconv/voice_mix.h).
 *     R3DG  the programs that ran (since 2.2, still version 7: older readers step over it): `cols`
 *           R3dGame, in the order they came to run; the record right before R3DE, written with it
 *           (r3d_games.h). None in a recording of HOME alone, a cut-off one or a replay clip: the
 *           header's titleId then says what ran at its start (a clip's: when it was saved).
 *     R3DE  end of a properly closed recording, the file's last record: an
 *           R3dEndInfo (len 16), timeUs = the recording's length. Readers take it
 *           from the file's last 32 bytes; a file without it was cut off.
 * Frames are column-major, RGB565, as the LCD stores them (column = screen x,
 * word 0 = bottom row). A file that was not closed properly ends with
 * whatever the SD card held (FAT does not zero preallocated clusters): readers
 * stop at the first record that is not plausible. Since version 7 a record of a type they do
 * not know ("R3D?" magic, len a multiple of 16, under 1 MB) is skipped, not taken for the end:
 * new record types keep their len a multiple of 16 (r3d_skippable).
 */
#include <stdint.h>

#define R3D_MAGIC_FILE   0x42443352u   /* "R3DB" */
/* The console's screen refresh (59.83 Hz). The recorder stamps a frame with the refresh its swap
   showed at (sysmod/source/front.h vb_swap_time, from 2026-11-30), so frame times are whole numbers
   of refreshes apart; readers that need a constant rate use a whole number of refreshes a frame. */
#define R3D_REFRESH_US   16713u
#define R3D_MAGIC_FRAME  0x46443352u   /* "R3DF" */
#define R3D_MAGIC_XFRAME 0x58443352u   /* "R3DX" */
#define R3D_MAGIC_YFRAME 0x59443352u   /* "R3DY" */
#define R3D_MAGIC_HFRAME 0x48443352u   /* "R3DH" */
#define R3D_MAGIC_QFRAME 0x51443352u   /* "R3DQ" */
#define R3D_MAGIC_CFRAME 0x43443352u   /* "R3DC" */
/* R3DD patches the previous bottom picture with literal C420 blocks.
   A 2400-byte LSB-first mask in C420 order, followed by one word per
   set bit, then zeroes to a 16-byte length. Never a key. A regular
   C420 key with bit 7 set asks the player to retain a reference.
   Older v7 readers can skip D records and display periodic full keys. */
#define R3D_MAGIC_DFRAME 0x44443352u
#define R3D_SCREEN_RETAIN 0x80u
#define R3D_MAGIC_PAD    0x50443352u   /* "R3DP" */
#define R3D_MAGIC_AUDIO  0x41443352u   /* "R3DA" */
#define R3D_MAGIC_DSPMEM 0x4D443352u   /* "R3DM" */
#define R3D_MAGIC_END    0x45443352u   /* "R3DE" */
#define R3D_MAGIC_INPUT  0x49443352u   /* "R3DI" */
#define R3D_MAGIC_VOICE  0x56443352u   /* "R3DV" */
#define R3D_MAGIC_GAMES  0x47443352u   /* "R3DG" */

#define R3D_VERSION      7u   /* 5: R3DQ and R3DH frames, bottom-screen-only mode; 6: R3DC frames;
                                 7: R3DI button presses, unknown record types skipped */
#define R3D_STREAM_AUDIO  2u
#define R3D_STREAM_DSPMEM 3u
#define R3D_STREAM_INPUT  4u
#define R3D_STREAM_VOICE  5u
#define R3D_STREAM_GAMES  6u
/* DSP output: 268111856 / 8192 Hz, 160 samples per DSP frame */
#define R3D_AUDIO_RATE_MHZ 32728498u
#define R3D_SCREEN_KEY   0x40u

/* After the samples of an R3DA record (optional, 16 bytes). */
typedef struct {
    uint16_t counter[2];   /* both DSP regions' frame counters when the frame was taken */
    uint16_t pollGapUs;    /* longest gap between the recorder's audio polls before it */
    uint16_t flags;        /* R3D_AUDIO_* */
    uint8_t  reserved[8];
} R3dAudioTrailer;
#define R3D_AUDIO_BOTH_CHANGED 1u   /* both regions changed in one poll (order guessed) */
#define R3D_AUDIO_RAW          2u   /* diagnostics (audio_debug): a raw read, not a frame */

/* Payload of the R3DE record. */
typedef struct {
    uint32_t framesTop;
    uint32_t framesBottom;
    uint32_t dropped;      /* frames the recorder could not keep */
    uint32_t reserved;
} R3dEndInfo;

/* One entry of the R3DG record: the program that runs from timeUs on, until the next entry. */
typedef struct {
    uint64_t titleId;      /* 0: none (HOME Menu alone) */
    uint32_t timeUs;       /* since recording start */
    uint32_t reserved;
} R3dGame;
#define R3D_GAMES_MAX 16u   /* entries; programs after them are not listed */

#define R3D_FILE_CLIP  1u   /* a replay clip (the last seconds), made by r3d_unwrap: galleries label it */
#define R3D_FILE_VOICE 4u   /* the recorder kept the microphone (R3DV records) */
#define R3D_FILE_INPUT 2u   /* the recorder kept the buttons (R3DI records), even if none were pressed */
#define R3D_FILE_MAIN_BOTTOM 8u   /* both screens, the bottom one the main (main_screen=bottom): its frames set the MP4's pace (2.0.0) */

/* One R3DI sample: the buttons, the Circle Pad and the touch screen from timeUs + dtMs on. */
typedef struct {
    uint16_t dtMs;         /* after the record's timeUs */
    uint16_t keys;         /* R3D_KEY_* (the PAD register's bits) */
    int8_t   cx, cy;       /* Circle Pad, -127..127 (up and right positive) */
    uint8_t  tx, ty;       /* touch: x / 2 (0..159), y (0..239); R3D_TOUCH_NONE when not touched */
} R3dInputSample;
#define R3D_TOUCH_NONE 0xFFu
enum {
    R3D_KEY_A = 1u << 0, R3D_KEY_B = 1u << 1, R3D_KEY_SELECT = 1u << 2, R3D_KEY_START = 1u << 3,
    R3D_KEY_RIGHT = 1u << 4, R3D_KEY_LEFT = 1u << 5, R3D_KEY_UP = 1u << 6, R3D_KEY_DOWN = 1u << 7,
    R3D_KEY_R = 1u << 8, R3D_KEY_L = 1u << 9, R3D_KEY_X = 1u << 10, R3D_KEY_Y = 1u << 11,
};
#define R3D_VOICE_MAX 1024u /* samples in one R3DV record (the recorder writes 256) */
#define R3D_INPUT_MAX 64u   /* samples in one R3DI record */

/* mode: what the file holds */
enum { R3D_MODE_FULL_TOP = 3, R3D_MODE_FULL_BOTH = 4, R3D_MODE_FULL_BOTTOM = 5 };

typedef struct {
    uint32_t magic;        /* R3D_MAGIC_FILE */
    uint32_t version;      /* 1-2 bench, 3 recorder */
    uint64_t titleId;      /* the program running at the start; 0: none, or made before 2.2 */
    uint8_t  isNew3ds;
    uint8_t  mode;
    uint8_t  fps;          /* target capture rate */
    uint8_t  flags;        /* R3D_FILE_*; 0 in files made before the replay buffer */
    uint32_t audioRate;    /* version 4: audio sample rate in mHz, 0 = no audio */
    uint64_t startTimeMs;  /* osGetTime(): ms since 1900-01-01 */
} R3dFileHeader;

typedef struct {
    uint32_t magic;
    uint32_t len;          /* payload bytes (frame) or bytes to skip (pad) */
    uint32_t timeUs;       /* since recording start */
    uint8_t  screen;       /* 0 top, 1 bottom; | R3D_SCREEN_KEY */
    uint8_t  srcFormat;    /* LCD format register (low byte) */
    uint16_t cols;         /* 400 / 320; rows = 240 */
} R3dRecHeader;

/* A record of a type this reader does not know that it may step over (version 7 on): an "R3D?"
   magic and a len a multiple of 16, under 1 MB. Anything else ends the data. */
#define R3D_SKIP_MAX (1u << 20)
static inline int r3d_skippable(uint32_t magic, uint32_t len)
{
    return (magic & 0x00FFFFFFu) == 0x00443352u && (len & 15u) == 0 && len <= R3D_SKIP_MAX;
}

/* A record's time that cannot be right: more than R3D_TIME_JUMP_US after the latest time read so far
   and past the end record's time (a damaged header: one bad byte made a 3 s recording claim 35 min).
   Readers keep such a record but at the latest time (a frame stays in place: the frames after it
   change it), or step over it (sound, voice, buttons). endUs 0: no end record (a recording that was
   not closed), nothing is known to compare with: the time is taken as it is. */
#define R3D_TIME_JUMP_US 10000000u
static inline int r3d_time_damaged(uint32_t timeUs, uint32_t latestUs, uint32_t endUs)
{
    return endUs && timeUs > latestUs && timeUs - latestUs > R3D_TIME_JUMP_US && timeUs > endUs &&
           timeUs - endUs > 1000000u;
}

/*
 * Replay clip (.rpl, "the last 30 seconds"): the recorder keeps its stream in a file of a fixed
 * size, new blocks over the oldest ones. Stream offset S is at file offset dataOff + S % ringBytes;
 * the file holds the stream's last ringBytes. When a clip is saved this header goes to the file's
 * start; r3d_unwrap (prep/) then makes an ordinary .r3d of the records in [start, end). No other
 * reader opens these files.
 */
#define R3D_MAGIC_RING   0x52443352u   /* "R3DR" */
#define R3D_RING_VERSION 1u
typedef struct {
    uint32_t magic;        /* R3D_MAGIC_RING */
    uint32_t version;      /* R3D_RING_VERSION */
    uint32_t dataOff;      /* file offset of the ring's data */
    uint32_t startUs;      /* timeUs of the clip's first record: the clip's time 0 (timeUs wraps: differences count) */
    uint64_t ringBytes;
    uint64_t start;        /* stream offset of the clip's first record (a key frame) */
    uint64_t end;          /* stream offset past its last record */
    uint32_t endUs;        /* recorder time when the clip was saved */
    uint32_t reserved;
    R3dFileHeader file;    /* the .r3d's header (startTimeMs: the clip's start) */
} R3dRingInfo;

#ifdef __cplusplus
static_assert(sizeof(R3dFileHeader) == 32, "R3dFileHeader");
static_assert(sizeof(R3dRecHeader) == 16, "R3dRecHeader");
#else
_Static_assert(sizeof(R3dFileHeader) == 32, "R3dFileHeader");
_Static_assert(sizeof(R3dRecHeader) == 16, "R3dRecHeader");
_Static_assert(sizeof(R3dAudioTrailer) == 16, "R3dAudioTrailer");
_Static_assert(sizeof(R3dEndInfo) == 16, "R3dEndInfo");
_Static_assert(sizeof(R3dInputSample) == 8, "R3dInputSample");
_Static_assert(sizeof(R3dRingInfo) == 80, "R3dRingInfo");
#endif

#endif
