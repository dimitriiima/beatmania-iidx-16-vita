/* mmx_vu1.h - MEGAMIX-VU1: the state shared by the VU1 interpreter (mmx_vu1.c) and the generated programs
   (mmx_vu1_gen.c, made by vu1gen.py on the user's machine) */
#pragma once
#include <stdint.h>
typedef struct {
    float (*vf)[4];
    float *acc;
    uint16_t *vi;
    float (*mem)[4];
    float q, i;
    uint32_t clip, top, itop;
    void (*kick)(uint32_t qaddr);
} Vu1x;
typedef struct {
    uint32_t at, n;                      /* load address and length (instructions) */
    const uint32_t *code;                /* lower, upper words: the microcode it was made from */
    int (*run)(Vu1x *s, uint32_t pc);    /* -> the address after its end, or -1 */
} Vu1xProg;
extern const Vu1xProg vu1x_progs[] __attribute__((weak));
extern const int vu1x_nprogs __attribute__((weak));
