#ifndef RDP_REF_H
#define RDP_REF_H
#include <stdint.h>
typedef struct {
    long pixels, tris, rects, load_texels, sync_full, errors, unknown, tmem_overflow, bad_writes;
    /* for the timing model */
    long spans, px_blend, px32, px16, px_tex, loads, load_rows, syncs, fill_px, cmds, px_blend16;
    long load_texels_aligned, tris_blend, spans_tri, spans_tri_blend, spans_rect, spans_rect_blend;
} rdpref_stats_t;
extern rdpref_stats_t rdpref_stats;
void rdpref_init(uint8_t *rdram, uint32_t size);
int rdpref_exec(const uint32_t *w, int nwords);
int rdpref_cmd_len(uint32_t w0);
#endif
