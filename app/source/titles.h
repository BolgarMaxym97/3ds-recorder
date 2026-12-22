/*
 * Names of the programs seen in recordings, from their own icon file (SMDH): installed ones, and a
 * game card while it is in. A name read once is kept on the SD card (REC_PATH_TITLES), so a card's
 * games keep theirs when it is out.
 */
#ifndef TITLES_H
#define TITLES_H

#include <3ds.h>

/* Before the Gallery's thread starts: programs not found earlier are looked for again. */
void titles_retry(void);
/* Finds the name if it is not known yet (reads the SD card): the Gallery's thread only. */
void titles_learn(u64 tid);
/* The name, NULL when not known. Any thread; the text stays where it is. */
const char *titles_name(u64 tid);

#endif
