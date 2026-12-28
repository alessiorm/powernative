// Stand-in for hle.h and dm.h (t_mewg_ram.c): only what android/mewg_ram.c uses. The real headers need Android on arm64; with these the gates run on any Linux host
#pragma once
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define LOG(...) do { fprintf(stderr, "[dm] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define die(...) do { LOG(__VA_ARGS__); abort(); } while (0)
typedef struct { char name[16]; uint8_t *base; char build_id[33]; int nro; } module_t;
extern module_t *g_mod; extern int g_nmod;
enum { OBS_MEWG_RAM = 68, OBS_MAX = 69 };
void gate_obs_set(int id, void (*fn)(uint64_t *regs, int param));
void dm_guest_heap_range(uint64_t *base, size_t *open_len);
int dm_guest_suspended(void);
