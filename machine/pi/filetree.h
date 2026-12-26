/* SPDX-License-Identifier: GPL-2.0-or-later
 * Count, copy and delete a file, or a folder with everything in it. Only
 * FatFs is used, so host/filetree_test.cpp can test this on a PC. */
#ifndef RK_FILETREE_H
#define RK_FILETREE_H
#include <stdint.h>
#include <fatfs/ff.h>

#define TREE_FILE_WORK 32768u       /* progress: a file counts as its bytes and this */
struct tree_total { uint32_t files, folders; uint64_t bytes, room; };
/* Called often, with the work done so far. false: stop. */
typedef bool (*tree_step)(void *arg, uint64_t done);

/* All return nullptr, or why it did not work; "exists" and "stopped" are for
   the caller to explain. tree_where() is then the name it happened at. Only
   one job at a time: another task's is refused. */
const char *tree_text(FRESULT r);
const char *tree_where(void);
extern FRESULT tree_last_error;      /* for diagnosis */
/* Adds to t. to: where it would be copied ("" for nowhere): room is what it
   needs on that drive, and names that would get too long are refused. */
const char *tree_count(const char *path, const char *to, tree_total *t, tree_step step, void *arg);
/* If it is there already: ASK returns "exists"; REPLACE replaces a file, or
   adds to a folder and replaces the files in it that have the same names;
   KEEP adds only what is missing, which also continues an interrupted copy.
   A file gets its name only once all of it is there. */
enum { TREE_ASK, TREE_REPLACE, TREE_KEEP };
const char *tree_copy(const char *from, const char *to, int over, tree_step step, void *arg);
const char *tree_delete(const char *path, tree_step step, void *arg);
/* Free bytes on the drive of this path, 0 if it cannot be read. */
uint64_t tree_room(const char *path);
#endif
