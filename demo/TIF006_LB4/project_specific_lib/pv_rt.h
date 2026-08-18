#ifndef PV_RT_H
#define PV_RT_H

#include <sanitizer/dfsan_interface.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===== 라벨 메타 ===== */
typedef struct {
  const char *name;
  unsigned    epoch;
} pv_label_meta_t;

#ifndef PV_MAX_LABELS
#define PV_MAX_LABELS 65536
#endif

extern pv_label_meta_t   pv_label_table[PV_MAX_LABELS];
extern _Atomic unsigned  pv_label_cnt;
extern _Atomic unsigned  pv_epoch;

/* ===== 패치 스코프(TLS) ===== */
extern _Thread_local unsigned pv_active_epoch;
extern _Thread_local unsigned pv_patch_depth;

/* ===== DFSan 라벨 → 메타 인덱스 ===== */
#ifndef PV_MAX_DFSAN_LABELS
#define PV_MAX_DFSAN_LABELS ((size_t)1ULL << (8u * sizeof(dfsan_label)))
#endif
extern int pv_meta_by_dfsan[PV_MAX_DFSAN_LABELS];

/* ===== 패치 스코프 유틸 ===== */
static inline void pv_on_patched_func_entry(void) {
		fprintf(stderr, "patched function start\n");
  if (pv_patch_depth++ == 0)
    pv_active_epoch = atomic_fetch_add(&pv_epoch, 1) + 1;
}

static inline void pv_on_patched_func_exit(void) {
  if (pv_patch_depth == 0) return;
  if (--pv_patch_depth == 0)
    pv_active_epoch = 0;
}

static inline void pv_scope_cleanup(int *_) {
  (void)_;
  pv_on_patched_func_exit();
}

#define PV_PATCHED_SCOPE \
  int __attribute__((cleanup(pv_scope_cleanup))) _pv_scope_guard = 0; \
  pv_on_patched_func_entry()

/* ===== 라벨 생성 / seed ===== */
static inline dfsan_label pv_make_label(const char *name) {
  unsigned mid = atomic_fetch_add(&pv_label_cnt, 1);
  if (mid >= PV_MAX_LABELS)
    mid = PV_MAX_LABELS - 1;

  pv_label_table[mid].name  = name;
  pv_label_table[mid].epoch = pv_active_epoch;

  dfsan_label L = dfsan_create_label(name, NULL);
  if (L)
    pv_meta_by_dfsan[(size_t)L] = (int)mid;
  return L;
}

static inline void pv_seed(void *addr, size_t n, const char *name) {
  dfsan_label L = pv_make_label(name);
  dfsan_set_label(L, addr, n);
}

static inline void pv_seed_if_clean(void *addr, size_t n, const char *name) {
  if (!addr || !n) return;
  if (dfsan_read_label(addr, n) != 0) return;
  if (pv_patch_depth > 0 && pv_active_epoch != 0)
    pv_seed(addr, n, name);
}

/* ===== union → leaf 복원 / 리포트 (.c에서 구현) ===== */
void pv_collect_leaf_labels(dfsan_label L, dfsan_label *out,
                            size_t *cnt, size_t max);
void pv_report_labels(const void *p, size_t n, const char *site);

/* ===== wrap 선언 ===== */
void *__real_memcpy(void *dest, const void *src, size_t n);
void *__real_memmove(void *dest, const void *src, size_t n);
void *__real_memset(void *s, int c, size_t n);

void *__wrap_memcpy(void *dest, const void *src, size_t n);
void *__wrap_memmove(void *dest, const void *src, size_t n);
void *__wrap_memset(void *s, int c, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* PV_RT_H */

