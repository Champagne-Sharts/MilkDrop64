#ifndef FAKEVRU_H
#define FAKEVRU_H
#include <stdint.h>
extern int fakevru_present;
void fakevru_init(int (*sound)(double));
void fakevru_time(double t);
int fakevru_cmd(const uint8_t *tx, int tl, uint8_t *rx, int rl);
#endif
