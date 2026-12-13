#ifndef NOVA_NSTR_H
#define NOVA_NSTR_H

#include <stddef.h>

/* ---- UTF-8: NOVA 문자열의 len · 인덱스 · 슬라이스는 바이트가 아니라 글자(코드 포인트) 단위 ---- */

/* 글자 수 */
int nova_utf8_count(const char* s, int byte_len);
/* char_index 번째 글자가 시작하는 바이트 위치 (char_index == 글자 수면 byte_len) */
int nova_utf8_offset(const char* s, int byte_len, int char_index);
/* byte_pos 에서 시작하는 글자의 바이트 길이 (1~4) */
int nova_utf8_char_len(const char* s, int byte_len, int byte_pos);

/* ---- 숫자 → 문자열: 정수는 소수점 없이, 아니면 되돌렸을 때 같은 값이 되는 가장 짧은 표현 ---- */
/* buf 는 64 바이트 이상. 쓴 길이를 돌려준다 */
int nova_format_number(double v, char* buf, size_t cap);

/* ---- 늘어나는 문자열 버퍼 ---- */
typedef struct {
    char* data;
    int len;
    int cap;
    int failed; /* 메모리 부족 */
} NovaStrBuf;

void nova_sb_init(NovaStrBuf* sb);
void nova_sb_append(NovaStrBuf* sb, const char* s, int len);
void nova_sb_append_cstr(NovaStrBuf* sb, const char* s);
void nova_sb_append_char(NovaStrBuf* sb, char c);
/* 버퍼 내용을 가져간다 (호출한 쪽이 free). 실패했으면 NULL */
char* nova_sb_take(NovaStrBuf* sb, int* out_len);
void nova_sb_free(NovaStrBuf* sb);

#endif
