#ifndef MD64_VRU_H
#define MD64_VRU_H
#include "types.h"
void vru_init(void);
void vru_poll(u32 now);            /* call once per frame; does at most a few joybus transactions */
int  vru_ready(void);              /* initialised and listening */
int  vru_found(void);              /* a VRU answered the identify command */
int  vru_hearing(void);            /* 1 while the VRU reports sound (status BUSY or a recent result) */
float vru_level(void);             /* 0..1, loudness of the last finished sound */
int  vru_take_onset(void);         /* once per sound start: 1, or 2 if found already playing (late) */
int  vru_diag_lines(char (*out)[40], int max);
void vru_set_type(int jp);         /* 0: US VRU (default), 1: Japanese VRS (experimental); restarts the VRU */
int  vru_type(void);
/* experimental "chop" sampling: while the VRU hears sound for ms, stop it, fetch a result (level) and
   start again (0 = off, the default) */
void vru_set_chop(int ms);
void vru_chop_counts(int *chops, int *chop_results, int *rearms);
int  vru_last_from_chop(void);     /* the last result came from a chop */

/* raw access for the VRU lab ROM (src/vrulab.c) */
#define VRU_BUS_N 24
typedef struct { u32 t; u8 tx[8], rx[8], tl, rl, rc, state, rep; } VruBus;   /* rep: identical status polls folded into this line */
int vru_raw_status(void);          /* last status read in LISTEN (0/1/3/5/7), -1 while not listening */
const char *vru_state_name(void);
int vru_port(void);
const u8 *vru_id(void);
int vru_id_status(void);           /* third byte of the last identify/status reply */
const u8 *vru_last_read2(void);
int vru_last_error(void);
int vru_result_count(void);        /* result blocks read so far */
const u8 *vru_result_raw(void);    /* last 36-byte result block */
void vru_counts(int *busy, int *end, int *cancel, int *errs, int *crc);
void vru_variants(int *w, int *st, int *cl, int *noword, int *tries);
const char *vru_log_line(int i);
int vru_combo(void);
int vru_combo_count(void);           /* how many layouts the driver tries */
int vru_is_us(void);                 /* the VRU reported itself as a US unit */               /* which command layout the driver is trying (0..59) */
const VruBus *vru_bus(int back);   /* 0 = most recent transaction */
#endif
