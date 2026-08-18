#include "pv_rt.h"
#include <stdlib.h>

/* ===== 전역 ===== */
pv_label_meta_t  pv_label_table[PV_MAX_LABELS];
_Atomic unsigned pv_label_cnt = 0;
_Atomic unsigned pv_epoch     = 0;

_Thread_local unsigned pv_active_epoch = 0;
_Thread_local unsigned pv_patch_depth  = 0;

int pv_meta_by_dfsan[PV_MAX_DFSAN_LABELS];

/* 초기화: DFSan 라벨 → 메타 인덱스 (-1=없음) */
__attribute__((constructor))
static void pv_init(void) {
  for (size_t i = 0; i < PV_MAX_DFSAN_LABELS; ++i)
    pv_meta_by_dfsan[i] = -1;
}

/* DFSan이 TU에서 이름을 dfs$pv_report_labels 로 바꿔버리는 경우를 위한 어댑터 */
__attribute__((weak))
void dfs$pv_report_labels(const void *p, size_t n, const char *site) {
  pv_report_labels(p, n, site);
}

/* ===== union label → leaf labels =====
 * LLVM 12 에서는:
 *   const struct dfsan_label_info *dfsan_get_label_info(dfsan_label)
 * 이게 정식이므로 이걸로 그대로 쓴다.
 */
void pv_collect_leaf_labels(dfsan_label L, dfsan_label *out,
                            size_t *cnt, size_t max) {
  if (L == 0 || *cnt >= max)
    return;

  const struct dfsan_label_info *info = dfsan_get_label_info(L);
  if (!info) {
    /* 비정상적인 경우: 그냥 leaf 취급 */
    if (*cnt < max)
      out[(*cnt)++] = L;
    return;
  }

  if (info->l1 == 0 && info->l2 == 0) {
    /* leaf */
    if (*cnt < max)
      out[(*cnt)++] = L;
    return;
  }

  if (info->l1)
    pv_collect_leaf_labels(info->l1, out, cnt, max);
  if (info->l2)
    pv_collect_leaf_labels(info->l2, out, cnt, max);
}

// /* ===== 리포트 ===== */
// void pv_report_labels(const void *p, size_t n, const char *site) {
//   dfsan_label L = dfsan_read_label(p, n);

//   fprintf(stderr, "=== PV report @ %s ===\n", site);
//   fprintf(stderr, "dfsan union-label id=%u\n", (unsigned)L);

//   dfsan_label leaves[128];
//   size_t cnt = 0;
//   pv_collect_leaf_labels(L, leaves, &cnt, 128);

//   if (cnt == 0) {
//     fprintf(stderr, "  (no taint)\n");
//     return;
//   }

//   for (size_t i = 0; i < cnt; ++i) {
//     dfsan_label leaf = leaves[i];
//     int mid = pv_meta_by_dfsan[(size_t)leaf];

//     if (mid >= 0) {
//       const char *nm = pv_label_table[mid].name ? pv_label_table[mid].name : "(null)";
//       unsigned    ep = pv_label_table[mid].epoch;
//       fprintf(stderr,
//               "  - leaf L=%u  meta[%d]: name=\"%s\" epoch=%u\n",
//               (unsigned)leaf, mid, nm, ep);
//     } else {
//       /* DFSan이 만든 label인데 우리가 메타 안 붙인 경우:
//          그래도 desc는 찍어주자 */
//       const struct dfsan_label_info *info = dfsan_get_label_info(leaf);
//       const char *desc = (info && info->desc) ? info->desc : "(no-desc)";
//       fprintf(stderr,
//               "  - leaf L=%u  (unmapped) desc=\"%s\"\n",
//               (unsigned)leaf, desc);
//     }
//   }
// }


void pv_report_labels(const void *p, size_t n, const char *site) {
  dfsan_label L = dfsan_read_label(p, n);

  fprintf(stderr, "=== PV report @ %s ===\n", site);
  fprintf(stderr, "dfsan union-label id=%u\n", (unsigned)L);

  dfsan_label leaves[128];
  size_t cnt = 0;
  pv_collect_leaf_labels(L, leaves, &cnt, 128);

  /* 이름들을 모아둘 집합. 최대 128개라고 가정 */
  char collected[128][256];
  size_t collected_cnt = 0;
  int has_nonnull_name = 0; /* (null) 말고 제대로 된 이름이 있는지 */

  if (cnt == 0) {
    fprintf(stderr, "  (no taint)\n");
    return;
  }

  for (size_t i = 0; i < cnt; ++i) {
    dfsan_label leaf = leaves[i];
    int mid = pv_meta_by_dfsan[(size_t)leaf];

    if (mid >= 0) {
      const char *nm = pv_label_table[mid].name ? pv_label_table[mid].name : "(null)";
      unsigned    ep = pv_label_table[mid].epoch;
      fprintf(stderr,
              "  - leaf L=%u  meta[%d]: name=\"%s\" epoch=%u\n",
              (unsigned)leaf, mid, nm, ep);

      /* 집합에 넣는 로직 */
      /* 1) 우선 원본 이름에서 '@' 앞까지만 자르기 */
      char base[256];
      if (strcmp(nm, "(null)") != 0) {
        /* 실제 이름일 때만 잘라서 사용 */
        size_t k = 0;
        while (nm[k] != '\0' && nm[k] != '@' && k < sizeof(base) - 1) {
          base[k] = nm[k];
          k++;
        }
        base[k] = '\0';
      } else {
        /* (null) 이면 그대로 넣는다 */
        strncpy(base, "(null)", sizeof(base));
        base[sizeof(base) - 1] = '\0';
      }

      /* 2) 이미 있는지 중복 검사 */
      int exists = 0;
      for (size_t j = 0; j < collected_cnt; ++j) {
        if (strcmp(collected[j], base) == 0) {
          exists = 1;
          break;
        }
      }

      /* 3) 없으면 추가 */
      if (!exists && collected_cnt < 128) {
        strncpy(collected[collected_cnt], base, sizeof(collected[collected_cnt]));
        collected[collected_cnt][sizeof(collected[collected_cnt]) - 1] = '\0';
        collected_cnt++;

        if (strcmp(base, "(null)") != 0) {
          has_nonnull_name = 1;
        }
      }

    } else {
      /* DFSan이 만든 label인데 우리가 메타 안 붙인 경우 */
      const struct dfsan_label_info *info = dfsan_get_label_info(leaf);
      const char *desc = (info && info->desc) ? info->desc : "(no-desc)";
      fprintf(stderr,
              "  - leaf L=%u  (unmapped) desc=\"%s\"\n",
              (unsigned)leaf, desc);
      /* unmapped 는 파일로는 안 써도 될 것 같아서 스킵 */
    }
  }

  /* 여기까지 오면 집합이 정리되어 있음.
     조건: 집합에 (null)만 있거나 아무것도 없으면 파일 만들지 않음. */
  if (collected_cnt == 0 || !has_nonnull_name) {
    /* 아무 것도 안 만든다 */
    return;
  }

  /* 실제 파일로 쓰기 */
  FILE *fp = fopen("/tmp/backward_taint.txt", "w");
  if (!fp) {
    /* 실패해도 굳이 프로그램 죽일 필요는 없음 */
    perror("fopen(/tmp/backward_taint.txt)");
    return;
  }

  for (size_t i = 0; i < collected_cnt; ++i) {
    if (strcmp(collected[i], "(null)") == 0)
      continue;  /* (null) 은 쓰지 않음 */
    fprintf(fp, "%s\n", collected[i]);
  }

  fclose(fp);
}





/* ===== libc wrap ===== */
void *__wrap_memcpy(void *dest, const void *src, size_t n) {
  void *ret = __real_memcpy(dest, src, n);
  pv_seed_if_clean(dest, n, "memcpy(dst)");
  return ret;
}

void *__wrap_memmove(void *dest, const void *src, size_t n) {
  void *ret = __real_memmove(dest, src, n);
  pv_seed_if_clean(dest, n, "memmove(dst)");
  return ret;
}

void *__wrap_memset(void *s, int c, size_t n) {
  void *ret = __real_memset(s, c, n);
  pv_seed_if_clean(s, n, "memset(dst)");
  return ret;
}

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

/* ========== bsearch ========== */
/* real prototype provided by linker wrapping mechanism */
void *__real_bsearch(const void *key, const void *base,
                     size_t nmemb, size_t size,
                     int (*compar)(const void *, const void *));

void *__wrap_bsearch(const void *key, const void *base,
                     size_t nmemb, size_t size,
                     int (*compar)(const void *, const void *)) {
  /* thin forwarder: do not alter dataflow/taint here */
  return __real_bsearch(key, base, nmemb, size, compar);
}

/* ========== realloc ========== */
void *__real_realloc(void *ptr, size_t size);

void *__wrap_realloc(void *ptr, size_t size) {
  /* thin forwarder; if you want to preserve/propagate labels, do it here */
  return __real_realloc(ptr, size);
}

/* ========== getopt ========== */
int __real_getopt(int argc, char * const argv[], const char *optstring);
extern char *optarg; /* global from getopt */

int __wrap_getopt(int argc, char * const argv[], const char *optstring) {
  /* thin forwarder. If you want to propagate taint from argv -> optarg,
     implement dfsan_set_label here. For now, just forward. */
  return __real_getopt(argc, argv, optstring);
}

/* ========== vfprintf ========== */
int __real_vfprintf(FILE *stream, const char *format, va_list ap);

int __wrap_vfprintf(FILE *stream, const char *format, va_list ap) {
  /* forward to real vfprintf */
  return __real_vfprintf(stream, format, ap);
}

