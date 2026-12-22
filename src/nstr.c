#include "nstr.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int nova_utf8_char_len(const char* s, int byte_len, int byte_pos) {
    if (!s || byte_pos >= byte_len) return 0;
    unsigned char c = (unsigned char)s[byte_pos];
    int n = 1;
    if (c >= 0xF0) n = 4;
    else if (c >= 0xE0) n = 3;
    else if (c >= 0xC0) n = 2;
    /* 깨진 시퀀스는 1 바이트씩 */
    if (byte_pos + n > byte_len) return 1;
    for (int i = 1; i < n; i++) {
        if (((unsigned char)s[byte_pos + i] & 0xC0) != 0x80) return 1;
    }
    return n;
}

/* 8 바이트가 전부 ASCII 인지 */
static inline int ascii8(const char* s) {
    uint64_t w;
    memcpy(&w, s, sizeof w);
    return (w & 0x8080808080808080ULL) == 0;
}

/* nova_utf8_char_len 과 같은 결과 (at < len). 가장 흔한 한 바이트 · 세 바이트 (한글) 를 먼저 본다 */
static inline int char_len_at(const char* s, int len, int at) {
    unsigned char c = (unsigned char)s[at];
    if (c < 0x80) return 1;
    if (c >= 0xE0 && c < 0xF0 && at + 3 <= len && ((unsigned char)s[at + 1] & 0xC0) == 0x80 &&
        ((unsigned char)s[at + 2] & 0xC0) == 0x80) return 3;
    return nova_utf8_char_len(s, len, at);
}

int nova_utf8_count(const char* s, int byte_len) {
    int count = 0;
    if (!s) return 0;
    for (int i = 0; i < byte_len;) {
        if (byte_len - i >= 8 && ascii8(s + i)) {
            i += 8;
            count += 8;
            continue;
        }
        for (int k = 0; k < 8 && i < byte_len; k++) {
            i += char_len_at(s, byte_len, i);
            count++;
        }
    }
    return count;
}

int nova_utf8_offset(const char* s, int byte_len, int char_index) {
    int i = 0, k = 0;
    if (!s) return 0;
    while (k < char_index && i < byte_len) {
        if (char_index - k >= 8 && byte_len - i >= 8 && ascii8(s + i)) {
            i += 8;
            k += 8;
            continue;
        }
        for (int m = 0; m < 8 && k < char_index && i < byte_len; m++, k++) i += char_len_at(s, byte_len, i);
    }
    return i;
}

int nova_format_number(double v, char* buf, size_t cap) {
    if (isnan(v)) return snprintf(buf, cap, "nan");
    if (isinf(v)) return snprintf(buf, cap, v < 0 ? "-inf" : "inf");
    if (v == 0.0) return snprintf(buf, cap, "0"); /* -0 도 0 */
    if (v == trunc(v) && fabs(v) < 1e16) {
        /* 빠른 길: 정수는 직접 숫자로 (snprintf("%.0f") 와 같은 글자, str(i) · 출력이 자주 지나간다) */
        if (cap >= 24) {
            long long n = (long long)v;
            unsigned long long u = n < 0 ? 0ULL - (unsigned long long)n : (unsigned long long)n;
            char tmp[24];
            int k = 0;
            do {
                tmp[k++] = (char)('0' + (int)(u % 10));
                u /= 10;
            } while (u);
            int len = 0;
            if (n < 0) buf[len++] = '-';
            while (k) buf[len++] = tmp[--k];
            buf[len] = '\0';
            return len;
        }
        return snprintf(buf, cap, "%.0f", v);
    }
    /* 되돌렸을 때 같은 값이 나오는 가장 짧은 자리수 (15 → 17) */
    for (int prec = 15; prec <= 17; prec++) {
        int n = snprintf(buf, cap, "%.*g", prec, v);
        if (strtod(buf, NULL) == v || prec == 17) return n;
    }
    return 0;
}

void nova_sb_init(NovaStrBuf* sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    sb->failed = 0;
}

static int sb_reserve(NovaStrBuf* sb, int extra) {
    if (sb->failed) return 0;
    if (extra < 0 || sb->len > 0x3fffffff - extra) {
        sb->failed = 1;
        return 0;
    }
    int need = sb->len + extra + 1;
    if (need <= sb->cap) return 1;
    int cap = sb->cap ? sb->cap : 32;
    while (cap < need) cap = cap > 0x1fffffff ? need : cap * 2;
    char* d = (char*)realloc(sb->data, (size_t)cap);
    if (!d) {
        sb->failed = 1;
        return 0;
    }
    sb->data = d;
    sb->cap = cap;
    return 1;
}

void nova_sb_append(NovaStrBuf* sb, const char* s, int len) {
    if (len <= 0 || !s) return;
    if (!sb_reserve(sb, len)) return;
    memcpy(sb->data + sb->len, s, (size_t)len);
    sb->len += len;
    sb->data[sb->len] = '\0';
}

void nova_sb_append_cstr(NovaStrBuf* sb, const char* s) {
    if (s) nova_sb_append(sb, s, (int)strlen(s));
}

void nova_sb_append_char(NovaStrBuf* sb, char c) {
    nova_sb_append(sb, &c, 1);
}

char* nova_sb_take(NovaStrBuf* sb, int* out_len) {
    if (sb->failed) {
        nova_sb_free(sb);
        return NULL;
    }
    if (!sb->data) {
        sb->data = (char*)malloc(1);
        if (!sb->data) return NULL;
        sb->data[0] = '\0';
    }
    char* d = sb->data;
    if (out_len) *out_len = sb->len;
    nova_sb_init(sb);
    return d;
}

void nova_sb_free(NovaStrBuf* sb) {
    free(sb->data);
    nova_sb_init(sb);
}
