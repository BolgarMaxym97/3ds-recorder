/*
 * A recording on the card by its name ("yyyymmdd_hhmmss.r3d"), read the same way whether it is a
 * .r3d or still a replay clip (.rpl) that prepare.c has not copied into one: prep/include/clip.h.
 */
#ifndef RECFILE_H
#define RECFILE_H

#include <3ds.h>
#include <stdbool.h>

#include "clip.h"

typedef struct {
    Handle f;
    R3dClip clip;   /* .fh: the header, .size: the recording's bytes */
} RecFile;

/* Stays where it is until closed (the clip reads through it). */
bool recfile_open(RecFile *r, const char *name);
void recfile_close(RecFile *r);
/* Bytes read (fewer at the end or on an error); any thread. */
u32 recfile_read(const RecFile *r, u64 off, void *buf, u32 len);

/* The folder's recordings while it is listed: a directory entry's recording name into `name` (20
   bytes) for a .r3d or .rpl of ours, *clip true for a .rpl. False: something else. */
bool recfile_entry(const FS_DirectoryEntry *e, char *name, bool *clip);

#endif
