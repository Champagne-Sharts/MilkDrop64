#ifndef MD64_CPUBENCH_H
#define MD64_CPUBENCH_H
#include "types.h"
#define CPUB_N 15
#define CPUB_MESH_NAME "Spinal Mixdown 2"   /* Unchained - Spinal Mixdown 2: the heaviest per-vertex code */
extern const char *const g_cpub_names[CPUB_N];
extern const unsigned char g_cpub_cyc[CPUB_N];
/* out[0..CPUB_N-1] results, out[CPUB_N] = batch status of the mesh preset (1 batched, 0 scalar, -1 none), out[CPUB_N+1] = its bank index */
void cpubench_run(int fb32, float *out);
#endif
