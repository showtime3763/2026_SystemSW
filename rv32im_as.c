#define _CRT_SECURE_NO_WARNINGS

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 상수 및 메모리 레이아웃 정의
 * ============================================================================ */
#define TEXT_BASE_ADDR   0x00010000u
#define STACK_TOP_ADDR   0x00040000u
#define MAX_LINE_LEN     1024
#define MAX_TOKENS       32

typedef enum {
    SEC_TEXT = 0,
    SEC_DATA = 1,
    SEC_BSS = 2,
    SEC_ABS = 3
} SectionType;

typedef enum {
    FMT_R,
    FMT_I,
    FMT_I_SHAMT,
    FMT_I_LOAD,
    FMT_I_JALR,
    FMT_S,
    FMT_B,
    FMT_U,
    FMT_J,
    FMT_SYS,
    FMT_CSR_REG,
    FMT_CSR_IMM
} InstFormat;

typedef struct {
    const char* name;
    InstFormat fmt;
    uint32_t opcode;
    uint32_t funct3;
    uint32_t funct7;
    uint32_t imm12_fixed; /* ecall, ebreak, fence, mret, wfi 등 고정 imm[11:0] */
} BaseInstSpec;

typedef struct {
    char* name;
    int64_t value;
    SectionType sec;
    bool defined;
    bool is_global;
    bool is_equ;
} Symbol;

typedef struct {
    uint8_t* buf;
    size_t size;
    size_t cap;
    uint32_t offset; /* 현재 섹션 내 바이트 오프셋 (시작 0 기준) */
} SectionBuf;

typedef struct {
    char* raw;
    int line_no;
} SourceLine;

/* ============================================================================
 * 전역 상태
 * ============================================================================ */
static const char* g_input_path = NULL;
static int g_error_count = 0;

static SectionBuf g_sec[3]; /* SEC_TEXT, SEC_DATA, SEC_BSS */
static SectionType g_cur_sec = SEC_TEXT;

static Symbol* g_syms = NULL;
static size_t g_sym_count = 0;
static size_t g_sym_cap = 0;

static SourceLine* g_lines = NULL;
static size_t g_line_count = 0;
static size_t g_line_cap = 0;

static FILE* g_lst_fp = NULL;

/* ============================================================================
 * 오류 보고 및 유틸리티 함수
 * ============================================================================ */
static void asm_error(int line_no, const char* msg) {
    fprintf(stderr, "%s:%d: 오류: %s\n",
        g_input_path ? g_input_path : "<input>", line_no, msg);
    g_error_count++;
}

static void* xmalloc(size_t sz) {
    void* p = malloc(sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "치명적 오류: 메모리 할당 실패\n");
        exit(EXIT_FAILURE);
    }
    return p;
}

static void* xrealloc(void* ptr, size_t sz) {
    void* p = realloc(ptr, sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "치명적 오류: 메모리 재할당 실패\n");
        exit(EXIT_FAILURE);
    }
    return p;
}

static char* xstrdup(const char* s) {
    size_t len = strlen(s);
    char* copy = (char*)xmalloc(len + 1);
    memcpy(copy, s, len + 1);
    return copy;
}

/* 2^k 바이트 경계로 올림 정렬합니다. */
static uint32_t align_up_u32(uint32_t val, uint32_t align) {
    if (align <= 1) return val;
    uint32_t rem = val % align;
    return (rem == 0) ? val : (val + (align - rem));
}

/* 섹션 버퍼에 1바이트를 추가합니다. (Pass 2에서 실제 바이트 기록용) */
static void sec_emit_byte(SectionBuf* s, uint8_t b) {
    if (s->size + 1 > s->cap) {
        s->cap = (s->cap == 0) ? 256 : s->cap * 2;
        s->buf = (uint8_t*)xrealloc(s->buf, s->cap);
    }
    s->buf[s->size++] = b;
}

/* 섹션 버퍼에 리틀엔디안 16비트 값을 기록합니다. */
static void sec_emit_u16_le(SectionBuf* s, uint16_t v) {
    sec_emit_byte(s, (uint8_t)(v & 0xFFu));
    sec_emit_byte(s, (uint8_t)((v >> 8) & 0xFFu));
}

/* 섹션 버퍼에 리틀엔디안 32비트 값을 기록합니다. */
static void sec_emit_u32_le(SectionBuf* s, uint32_t v) {
    sec_emit_byte(s, (uint8_t)(v & 0xFFu));
    sec_emit_byte(s, (uint8_t)((v >> 8) & 0xFFu));
    sec_emit_byte(s, (uint8_t)((v >> 16) & 0xFFu));
    sec_emit_byte(s, (uint8_t)((v >> 24) & 0xFFu));
}

/* Pass 2에서 섹션 버퍼를 align 바이트 경계까지 0으로 패딩합니다. */
static void sec_pad_to_align(SectionBuf* s, uint32_t align) {
    if (align <= 1) return;
    while ((s->size % align) != 0) {
        sec_emit_byte(s, 0x00);
    }
}

/* 현재 활성 섹션의 실제 메모리 주소를 반환합니다.
 * .text는 TEXT_BASE_ADDR(0x00010000)부터 시작하고,
 * .data는 (.text 끝의 16바이트 정렬 주소)부터 시작합니다. */
static uint32_t current_pc(void) {
    if (g_cur_sec == SEC_TEXT) {
        return TEXT_BASE_ADDR + g_sec[SEC_TEXT].offset;
    }
    else if (g_cur_sec == SEC_DATA) {
        uint32_t data_base = align_up_u32(TEXT_BASE_ADDR + g_sec[SEC_TEXT].offset, 16);
        return data_base + g_sec[SEC_DATA].offset;
    }
    else {
        uint32_t data_base = align_up_u32(TEXT_BASE_ADDR + g_sec[SEC_TEXT].offset, 16);
        uint32_t bss_base = align_up_u32(data_base + g_sec[SEC_DATA].offset, 16);
        return bss_base + g_sec[SEC_BSS].offset;
    }
}

/* ============================================================================
 * 심볼 테이블 관리
 * ============================================================================ */
static Symbol* find_symbol(const char* name) {
    for (size_t i = 0; i < g_sym_count; i++) {
        if (strcmp(g_syms[i].name, name) == 0) {
            return &g_syms[i];
        }
    }
    return NULL;
}

static Symbol* get_or_create_symbol(const char* name) {
    Symbol* s = find_symbol(name);
    if (s) return s;
    if (g_sym_count + 1 > g_sym_cap) {
        g_sym_cap = (g_sym_cap == 0) ? 128 : g_sym_cap * 2;
        g_syms = (Symbol*)xrealloc(g_syms, g_sym_cap * sizeof(Symbol));
    }
    Symbol* ns = &g_syms[g_sym_count++];
    ns->name = xstrdup(name);
    ns->value = 0;
    ns->sec = SEC_TEXT;
    ns->defined = false;
    ns->is_global = false;
    ns->is_equ = false;
    return ns;
}

static void init_predefined_symbols(void) {
    Symbol* tstart = get_or_create_symbol("TEXT_START");
    tstart->value = (int64_t)TEXT_BASE_ADDR;
    tstart->sec = SEC_ABS;
    tstart->defined = true;
    tstart->is_global = true;

    Symbol* sp_top = get_or_create_symbol("_stack_top");
    sp_top->value = (int64_t)STACK_TOP_ADDR;
    sp_top->sec = SEC_ABS;
    sp_top->defined = true;
    sp_top->is_global = true;

    const char* dyn_syms[3] = { "_data_start", "_bss_start", "_bss_end" };
    for (int i = 0; i < 3; i++) {
        Symbol* ds = get_or_create_symbol(dyn_syms[i]);
        ds->defined = true;
        ds->is_global = true;
    }
}

/* Pass 1 종료 후 _data_start, _bss_start, _bss_end 값을 확정합니다. */
static void finalize_layout_symbols(void) {
    uint32_t text_end = TEXT_BASE_ADDR + g_sec[SEC_TEXT].offset;
    uint32_t data_start = align_up_u32(text_end, 16);
    uint32_t data_end = data_start + g_sec[SEC_DATA].offset;
    uint32_t bss_start = align_up_u32(data_end, 16);
    uint32_t bss_end = bss_start + g_sec[SEC_BSS].offset;

    Symbol* s_data = find_symbol("_data_start");
    if (s_data) {
        s_data->value = (int64_t)data_start;
        s_data->sec = SEC_DATA;
        s_data->defined = true;
    }
    Symbol* s_bss_s = find_symbol("_bss_start");
    if (s_bss_s) {
        s_bss_s->value = (int64_t)bss_start;
        s_bss_s->sec = SEC_BSS;
        s_bss_s->defined = true;
    }
    Symbol* s_bss_e = find_symbol("_bss_end");
    if (s_bss_e) {
        s_bss_e->value = (int64_t)bss_end;
        s_bss_e->sec = SEC_BSS;
        s_bss_e->defined = true;
    }
}

/* ============================================================================
 * 레지스터 및 CSR 파싱
 * ============================================================================ */
static int parse_register(const char* tok) {
    if (!tok || tok[0] == '\0') return -1;

    /* x0 ~ x31 파싱 */
    if (tok[0] == 'x' || tok[0] == 'X') {
        if (tok[1] == '\0') return -1;
        char* endp = NULL;
        long val = strtol(tok + 1, &endp, 10);
        if (*endp == '\0' && val >= 0 && val <= 31) {
            return (int)val;
        }
    }

    /* ABI 이름 파싱 */
    static const char* abi_names[32] = {
        "zero", "ra", "sp", "gp", "tp",
        "t0", "t1", "t2",
        "s0", "s1",
        "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
        "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11",
        "t3", "t4", "t5", "t6"
    };
    for (int i = 0; i < 32; i++) {
        if (strcmp(tok, abi_names[i]) == 0) {
            return i;
        }
    }
    if (strcmp(tok, "fp") == 0) {
        return 8; /* fp == s0 == x8 */
    }
    return -1;
}

/* 숫자 리터럴(10진수, 0x 16진수, 0b 2진수, 음수, 'A' 문자 상수) 파싱 */
static bool parse_number_literal(const char* tok, int64_t* out_val) {
    if (!tok || tok[0] == '\0') return false;

    /* 문자 상수: 예) 'A', '\n', '\0' */
    if (tok[0] == '\'') {
        size_t len = strlen(tok);
        if (len == 3 && tok[2] == '\'') {
            *out_val = (int64_t)(uint8_t)tok[1];
            return true;
        }
        if (len == 4 && tok[1] == '\\' && tok[3] == '\'') {
            char esc = 0;
            switch (tok[2]) {
            case 'n':  esc = '\n'; break;
            case 'r':  esc = '\r'; break;
            case 't':  esc = '\t'; break;
            case '0':  esc = '\0'; break;
            case '\\': esc = '\\'; break;
            case '\'': esc = '\''; break;
            default:   return false;
            }
            *out_val = (int64_t)(uint8_t)esc;
            return true;
        }
        return false;
    }

    bool neg = false;
    const char* p = tok;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }
    if (*p == '\0') return false;

    uint64_t mag = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (*p == '\0') return false;
        for (; *p; p++) {
            int d = -1;
            if (*p >= '0' && *p <= '9') d = *p - '0';
            else if (*p >= 'a' && *p <= 'f') d = 10 + (*p - 'a');
            else if (*p >= 'A' && *p <= 'F') d = 10 + (*p - 'A');
            else return false;
            mag = mag * 16u + (uint64_t)d;
        }
    }
    else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
        p += 2;
        if (*p == '\0') return false;
        for (; *p; p++) {
            if (*p == '0') mag = mag * 2u;
            else if (*p == '1') mag = mag * 2u + 1u;
            else return false;
        }
    }
    else {
        for (; *p; p++) {
            if (!isdigit((unsigned char)*p)) return false;
            mag = mag * 10u + (uint64_t)(*p - '0');
        }
    }

    if (neg) {
        *out_val = -(int64_t)mag;
    }
    else {
        *out_val = (int64_t)mag;
    }
    return true;
}

/* CSR 이름 또는 숫자 주소 파싱 (0 ~ 4095) */
static bool parse_csr(const char* tok, uint32_t* out_csr) {
    if (!tok || tok[0] == '\0') return false;

    static const struct {
        const char* name;
        uint32_t addr;
    } csr_map[] = {
        { "mstatus",  0x300 },
        { "mie",      0x304 },
        { "mtvec",    0x305 },
        { "mscratch", 0x340 },
        { "mepc",     0x341 },
        { "mcause",   0x342 },
        { "mtval",    0x343 },
        { "mip",      0x344 },
        { "mhartid",  0xF14 }
    };
    for (size_t i = 0; i < sizeof(csr_map) / sizeof(csr_map[0]); i++) {
        if (strcmp(tok, csr_map[i].name) == 0) {
            *out_csr = csr_map[i].addr;
            return true;
        }
    }

    int64_t val = 0;
    if (parse_number_literal(tok, &val) && val >= 0 && val <= 0xFFF) {
        *out_csr = (uint32_t)val;
        return true;
    }
    return false;
}

/* 정수 또는 심볼(.equ 상수 / 라벨) 값을 평가합니다.
 * allow_undefined_in_pass1이 true이면 Pass 1에서 미정의 심볼도 0으로 간주합니다. */
 /* 전방 선언 */
typedef struct {
    const char* p;
    int line_no;
    bool is_pass2;
    bool ok;
    bool all_resolved;
} ExprCtx;

/* ExprCtx 정의 이후에 전방 선언 배치 */
static int64_t expr_parse_bitwise_or(ExprCtx* c);

static void expr_skip_ws(ExprCtx* c) {
    while (*c->p && isspace((unsigned char)*c->p)) {
        c->p++;
    }
}

static int64_t expr_parse_primary(ExprCtx* c) {
    expr_skip_ws(c);
    if (!c->ok) return 0;

    if (*c->p == '(') {
        c->p++;
        int64_t val = expr_parse_bitwise_or(c);
        expr_skip_ws(c);
        if (*c->p != ')') {
            asm_error(c->line_no, "수식의 닫는 괄호 ')'가 없습니다.");
            c->ok = false;
            return 0;
        }
        c->p++;
        return val;
    }

    if (*c->p == '\'') {
        const char* start = c->p;
        c->p++;
        if (*c->p == '\\' && c->p[1] != '\0' && c->p[2] == '\'') {
            c->p += 3;
        }
        else if (*c->p != '\0' && c->p[1] == '\'') {
            c->p += 2;
        }
        else {
            asm_error(c->line_no, "잘못된 문자 상수 형식입니다.");
            c->ok = false;
            return 0;
        }
        size_t n = (size_t)(c->p - start);
        char lit[16];
        if (n >= sizeof(lit)) {
            c->ok = false;
            return 0;
        }
        memcpy(lit, start, n);
        lit[n] = '\0';
        int64_t v = 0;
        if (!parse_number_literal(lit, &v)) {
            asm_error(c->line_no, "문자 상수를 해석할 수 없습니다.");
            c->ok = false;
            return 0;
        }
        return v;
    }

    if (isdigit((unsigned char)*c->p)) {
        const char* start = c->p;
        if (c->p[0] == '0' && (c->p[1] == 'x' || c->p[1] == 'X')) {
            c->p += 2;
            while (isxdigit((unsigned char)*c->p)) c->p++;
        }
        else if (c->p[0] == '0' && (c->p[1] == 'b' || c->p[1] == 'B')) {
            c->p += 2;
            while (*c->p == '0' || *c->p == '1') c->p++;
        }
        else {
            while (isdigit((unsigned char)*c->p)) c->p++;
        }
        size_t n = (size_t)(c->p - start);
        char num_buf[128];
        if (n == 0 || n >= sizeof(num_buf)) {
            asm_error(c->line_no, "잘못된 숫자 형식입니다.");
            c->ok = false;
            return 0;
        }
        memcpy(num_buf, start, n);
        num_buf[n] = '\0';
        int64_t v = 0;
        if (!parse_number_literal(num_buf, &v)) {
            char msg[160];
            snprintf(msg, sizeof(msg), "잘못된 숫자 형식: '%s'", num_buf);
            asm_error(c->line_no, msg);
            c->ok = false;
            return 0;
        }
        return v;
    }

    if (isalpha((unsigned char)*c->p) || *c->p == '_' || *c->p == '.') {
        const char* start = c->p;
        while (isalnum((unsigned char)*c->p) || *c->p == '_' || *c->p == '.') {
            c->p++;
        }
        size_t n = (size_t)(c->p - start);
        char sym_buf[128];
        if (n == 0 || n >= sizeof(sym_buf)) {
            asm_error(c->line_no, "심볼 이름이 너무 깁니다.");
            c->ok = false;
            return 0;
        }
        memcpy(sym_buf, start, n);
        sym_buf[n] = '\0';

        Symbol* s = find_symbol(sym_buf);
        if (s && s->defined) {
            return s->value;
        }
        if (!c->is_pass2) {
            c->all_resolved = false;
            return 0;
        }
        char msg[160];
        snprintf(msg, sizeof(msg), "미정의 심볼 또는 잘못된 숫자 형식: '%s'", sym_buf);
        asm_error(c->line_no, msg);
        c->ok = false;
        return 0;
    }

    asm_error(c->line_no, "수식에서 예상치 못한 토큰을 만났습니다.");
    c->ok = false;
    return 0;
}

static int64_t expr_parse_unary(ExprCtx* c) {
    expr_skip_ws(c);
    if (!c->ok) return 0;
    if (*c->p == '+') {
        c->p++;
        return expr_parse_unary(c);
    }
    if (*c->p == '-') {
        c->p++;
        return -expr_parse_unary(c);
    }
    if (*c->p == '~') {
        c->p++;
        return ~expr_parse_unary(c);
    }
    return expr_parse_primary(c);
}

static int64_t expr_parse_mul_div(ExprCtx* c) {
    int64_t v = expr_parse_unary(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '*') {
            c->p++;
            v *= expr_parse_unary(c);
        }
        else if (*c->p == '/') {
            c->p++;
            int64_t rhs = expr_parse_unary(c);
            if (rhs == 0) {
                asm_error(c->line_no, "수식에서 0으로 나눌 수 없습니다.");
                c->ok = false;
                return 0;
            }
            v /= rhs;
        }
        else {
            break;
        }
    }
    return v;
}

static int64_t expr_parse_add_sub(ExprCtx* c) {
    int64_t v = expr_parse_mul_div(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '+') {
            c->p++;
            v += expr_parse_mul_div(c);
        }
        else if (*c->p == '-') {
            c->p++;
            v -= expr_parse_mul_div(c);
        }
        else {
            break;
        }
    }
    return v;
}

static int64_t expr_parse_shift(ExprCtx* c) {
    int64_t v = expr_parse_add_sub(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (c->p[0] == '<' && c->p[1] == '<') {
            c->p += 2;
            int64_t sh = expr_parse_add_sub(c);
            if (sh < 0 || sh >= 62) {
                asm_error(c->line_no, "시프트 개수가 유효 범위를 벗어났습니다.");
                c->ok = false;
                return 0;
            }
            v = (int64_t)((uint64_t)v << (unsigned int)sh);
        }
        else if (c->p[0] == '>' && c->p[1] == '>') {
            c->p += 2;
            int64_t sh = expr_parse_add_sub(c);
            if (sh < 0 || sh >= 62) {
                asm_error(c->line_no, "시프트 개수가 유효 범위를 벗어났습니다.");
                c->ok = false;
                return 0;
            }
            v >>= (unsigned int)sh;
        }
        else {
            break;
        }
    }
    return v;
}

static int64_t expr_parse_bitwise_and(ExprCtx* c) {
    int64_t v = expr_parse_shift(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '&') {
            c->p++;
            v &= expr_parse_shift(c);
        }
        else {
            break;
        }
    }
    return v;
}

static int64_t expr_parse_bitwise_xor(ExprCtx* c) {
    int64_t v = expr_parse_bitwise_and(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '^') {
            c->p++;
            v ^= expr_parse_bitwise_and(c);
        }
        else {
            break;
        }
    }
    return v;
}

static int64_t expr_parse_bitwise_or(ExprCtx* c) {
    int64_t v = expr_parse_bitwise_xor(c);
    while (c->ok) {
        expr_skip_ws(c);
        if (*c->p == '|') {
            c->p++;
            v |= expr_parse_bitwise_xor(c);
        }
        else {
            break;
        }
    }
    return v;
}

static bool eval_value(const char* tok, int line_no, bool is_pass2,
    int64_t* out_val, bool* out_resolved) {
    if (out_resolved) *out_resolved = true;
    if (!tok || tok[0] == '\0') {
        asm_error(line_no, "빈 값/피연산자입니다.");
        return false;
    }

    ExprCtx ctx;
    ctx.p = tok;
    ctx.line_no = line_no;
    ctx.is_pass2 = is_pass2;
    ctx.ok = true;
    ctx.all_resolved = true;

    int64_t res = expr_parse_bitwise_or(&ctx);
    expr_skip_ws(&ctx);
    if (!ctx.ok) {
        return false;
    }
    if (*ctx.p != '\0') {
        char buf[160];
        snprintf(buf, sizeof(buf), "미정의 심볼 또는 잘못된 숫자 형식: '%s'", tok);
        asm_error(line_no, buf);
        return false;
    }

    if (out_resolved) *out_resolved = ctx.all_resolved;
    *out_val = res;
    return true;
}

/* 메모리 피연산자 imm(rs1) 또는 (rs1) 파싱 */
static bool parse_mem_operand(const char* tok, int line_no, bool is_pass2,
    int64_t* out_imm, int* out_rs1) {
    if (!tok) return false;
    const char* lp = strchr(tok, '(');
    if (!lp) {
        asm_error(line_no, "잘못된 메모리 피연산자 형식입니다. (예: 4(sp) 또는 (a0))");
        return false;
    }
    const char* rp = strchr(lp + 1, ')');
    if (!rp || rp[1] != '\0') {
        asm_error(line_no, "메모리 피연산자의 괄호 형식이 올바르지 않습니다.");
        return false;
    }

    size_t reg_len = (size_t)(rp - (lp + 1));
    if (reg_len == 0 || reg_len >= 32) {
        asm_error(line_no, "메모리 피연산자 내부 레지스터가 잘못되었습니다.");
        return false;
    }
    char reg_buf[32];
    memcpy(reg_buf, lp + 1, reg_len);
    reg_buf[reg_len] = '\0';

    int reg = parse_register(reg_buf);
    if (reg < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "잘못된 베이스 레지스터 '%s'", reg_buf);
        asm_error(line_no, msg);
        return false;
    }
    *out_rs1 = reg;

    if (lp == tok) {
        /* (rs1) 형태 -> 오프셋 0 */
        *out_imm = 0;
        return true;
    }

    size_t imm_len = (size_t)(lp - tok);
    if (imm_len >= 128) {
        asm_error(line_no, "메모리 오프셋 토큰이 너무 깁니다.");
        return false;
    }
    char imm_buf[128];
    memcpy(imm_buf, tok, imm_len);
    imm_buf[imm_len] = '\0';

    int64_t v = 0;
    if (!eval_value(imm_buf, line_no, is_pass2, &v, NULL)) {
        return false;
    }
    *out_imm = v;
    return true;
}

/* ============================================================================
 * RISC-V 32비트 명령어 인코딩 (R / I / S / B / U / J / System / CSR)
 * ============================================================================ */
static uint32_t encode_r(uint32_t opcode, uint32_t funct3, uint32_t funct7,
    uint32_t rd, uint32_t rs1, uint32_t rs2) {
    return ((funct7 & 0x7Fu) << 25) |
        ((rs2 & 0x1Fu) << 20) |
        ((rs1 & 0x1Fu) << 15) |
        ((funct3 & 0x7u) << 12) |
        ((rd & 0x1Fu) << 7) |
        (opcode & 0x7Fu);
}

static uint32_t encode_i(uint32_t opcode, uint32_t funct3,
    uint32_t rd, uint32_t rs1, int32_t imm12) {
    uint32_t uimm = (uint32_t)imm12 & 0xFFFu;
    return (uimm << 20) |
        ((rs1 & 0x1Fu) << 15) |
        ((funct3 & 0x7u) << 12) |
        ((rd & 0x1Fu) << 7) |
        (opcode & 0x7Fu);
}

/* S-type: imm[11:5]는 [31:25], imm[4:0]는 [11:7]에 배치 */
static uint32_t encode_s(uint32_t opcode, uint32_t funct3,
    uint32_t rs1, uint32_t rs2, int32_t imm12) {
    uint32_t uimm = (uint32_t)imm12 & 0xFFFu;
    uint32_t imm_hi = (uimm >> 5) & 0x7Fu; /* imm[11:5] */
    uint32_t imm_lo = uimm & 0x1Fu;        /* imm[4:0]  */
    return (imm_hi << 25) |
        ((rs2 & 0x1Fu) << 20) |
        ((rs1 & 0x1Fu) << 15) |
        ((funct3 & 0x7u) << 12) |
        (imm_lo << 7) |
        (opcode & 0x7Fu);
}

/* B-type: imm[12]->[31], imm[10:5]->[30:25], imm[4:1]->[11:8], imm[11]->[7] */
static uint32_t encode_b(uint32_t opcode, uint32_t funct3,
    uint32_t rs1, uint32_t rs2, int32_t offset) {
    uint32_t u = (uint32_t)offset;
    uint32_t bit12 = (u >> 12) & 0x1u;
    uint32_t bits10_5 = (u >> 5) & 0x3Fu;
    uint32_t bits4_1 = (u >> 1) & 0xFu;
    uint32_t bit11 = (u >> 11) & 0x1u;
    return (bit12 << 31) |
        (bits10_5 << 25) |
        ((rs2 & 0x1Fu) << 20) |
        ((rs1 & 0x1Fu) << 15) |
        ((funct3 & 0x7u) << 12) |
        (bits4_1 << 8) |
        (bit11 << 7) |
        (opcode & 0x7Fu);
}

static uint32_t encode_u(uint32_t opcode, uint32_t rd, uint32_t imm20_shifted) {
    return (imm20_shifted & 0xFFFFF000u) |
        ((rd & 0x1Fu) << 7) |
        (opcode & 0x7Fu);
}

/* J-type: imm[20]->[31], imm[10:1]->[30:21], imm[11]->[20], imm[19:12]->[19:12] */
static uint32_t encode_j(uint32_t opcode, uint32_t rd, int32_t offset) {
    uint32_t u = (uint32_t)offset;
    uint32_t bit20 = (u >> 20) & 0x1u;
    uint32_t bits10_1 = (u >> 1) & 0x3FFu;
    uint32_t bit11 = (u >> 11) & 0x1u;
    uint32_t bits19_12 = (u >> 12) & 0xFFu;
    return (bit20 << 31) |
        (bits10_1 << 21) |
        (bit11 << 20) |
        (bits19_12 << 12) |
        ((rd & 0x1Fu) << 7) |
        (opcode & 0x7Fu);
}

/* ============================================================================
 * 56개 기본 명령어 테이블 정의
 * ============================================================================ */
static const BaseInstSpec g_base_insts[] = {
    /* R-type 기본 정수 연산 (10) */
    { "add",    FMT_R,       0x33, 0x0, 0x00, 0 },
    { "sub",    FMT_R,       0x33, 0x0, 0x20, 0 },
    { "sll",    FMT_R,       0x33, 0x1, 0x00, 0 },
    { "slt",    FMT_R,       0x33, 0x2, 0x00, 0 },
    { "sltu",   FMT_R,       0x33, 0x3, 0x00, 0 },
    { "xor",    FMT_R,       0x33, 0x4, 0x00, 0 },
    { "srl",    FMT_R,       0x33, 0x5, 0x00, 0 },
    { "sra",    FMT_R,       0x33, 0x5, 0x20, 0 },
    { "or",     FMT_R,       0x33, 0x6, 0x00, 0 },
    { "and",    FMT_R,       0x33, 0x7, 0x00, 0 },

    /* R-type M 확장 (8) */
    { "mul",    FMT_R,       0x33, 0x0, 0x01, 0 },
    { "mulh",   FMT_R,       0x33, 0x1, 0x01, 0 },
    { "mulhsu", FMT_R,       0x33, 0x2, 0x01, 0 },
    { "mulhu",  FMT_R,       0x33, 0x3, 0x01, 0 },
    { "div",    FMT_R,       0x33, 0x4, 0x01, 0 },
    { "divu",   FMT_R,       0x33, 0x5, 0x01, 0 },
    { "rem",    FMT_R,       0x33, 0x6, 0x01, 0 },
    { "remu",   FMT_R,       0x33, 0x7, 0x01, 0 },

    /* I-type 산술·논리·시프트 (9) */
    { "addi",   FMT_I,       0x13, 0x0, 0x00, 0 },
    { "slti",   FMT_I,       0x13, 0x2, 0x00, 0 },
    { "sltiu",  FMT_I,       0x13, 0x3, 0x00, 0 },
    { "xori",   FMT_I,       0x13, 0x4, 0x00, 0 },
    { "ori",    FMT_I,       0x13, 0x6, 0x00, 0 },
    { "andi",   FMT_I,       0x13, 0x7, 0x00, 0 },
    { "slli",   FMT_I_SHAMT, 0x13, 0x1, 0x00, 0 },
    { "srli",   FMT_I_SHAMT, 0x13, 0x5, 0x00, 0 },
    { "srai",   FMT_I_SHAMT, 0x13, 0x5, 0x20, 0 },

    /* I-type 로드 (5) */
    { "lb",     FMT_I_LOAD,  0x03, 0x0, 0x00, 0 },
    { "lh",     FMT_I_LOAD,  0x03, 0x1, 0x00, 0 },
    { "lw",     FMT_I_LOAD,  0x03, 0x2, 0x00, 0 },
    { "lbu",    FMT_I_LOAD,  0x03, 0x4, 0x00, 0 },
    { "lhu",    FMT_I_LOAD,  0x03, 0x5, 0x00, 0 },

    /* I-type 간접 점프 (1) */
    { "jalr",   FMT_I_JALR,  0x67, 0x0, 0x00, 0 },

    /* S-type 저장 (3) */
    { "sb",     FMT_S,       0x23, 0x0, 0x00, 0 },
    { "sh",     FMT_S,       0x23, 0x1, 0x00, 0 },
    { "sw",     FMT_S,       0x23, 0x2, 0x00, 0 },

    /* B-type 분기 (6) */
    { "beq",    FMT_B,       0x63, 0x0, 0x00, 0 },
    { "bne",    FMT_B,       0x63, 0x1, 0x00, 0 },
    { "blt",    FMT_B,       0x63, 0x4, 0x00, 0 },
    { "bge",    FMT_B,       0x63, 0x5, 0x00, 0 },
    { "bltu",   FMT_B,       0x63, 0x6, 0x00, 0 },
    { "bgeu",   FMT_B,       0x63, 0x7, 0x00, 0 },

    /* U-type (2) */
    { "lui",    FMT_U,       0x37, 0x0, 0x00, 0 },
    { "auipc",  FMT_U,       0x17, 0x0, 0x00, 0 },

    /* J-type (1) */
    { "jal",    FMT_J,       0x6F, 0x0, 0x00, 0 },

    /* 시스템·특권 (5) */
    { "ecall",  FMT_SYS,     0x73, 0x0, 0x00, 0x000 },
    { "ebreak", FMT_SYS,     0x73, 0x0, 0x00, 0x001 },
    { "fence",  FMT_SYS,     0x0F, 0x0, 0x00, 0x033 }, /* IORW=0011 -> 0x033 */
    { "mret",   FMT_SYS,     0x73, 0x0, 0x00, 0x302 },
    { "wfi",    FMT_SYS,     0x73, 0x0, 0x00, 0x105 },

    /* CSR (6) */
    { "csrrw",  FMT_CSR_REG, 0x73, 0x1, 0x00, 0 },
    { "csrrs",  FMT_CSR_REG, 0x73, 0x2, 0x00, 0 },
    { "csrrc",  FMT_CSR_REG, 0x73, 0x3, 0x00, 0 },
    { "csrrwi", FMT_CSR_IMM, 0x73, 0x5, 0x00, 0 },
    { "csrrsi", FMT_CSR_IMM, 0x73, 0x6, 0x00, 0 },
    { "csrrci", FMT_CSR_IMM, 0x73, 0x7, 0x00, 0 }
};

static const BaseInstSpec* find_base_inst(const char* mnem) {
    for (size_t i = 0; i < sizeof(g_base_insts) / sizeof(g_base_insts[0]); i++) {
        if (strcmp(g_base_insts[i].name, mnem) == 0) {
            return &g_base_insts[i];
        }
    }
    return NULL;
}

/* ============================================================================
 * 상위/하위 12비트 분할 헬퍼 (li / la 규칙)
 * hi = (val + 0x800) >> 12, lo = val - (hi << 12), lo in [-2048, 2047]
 * C 표준에서 음수 좌측 시프트 UB를 피하기 위해 int64_t로 연산합니다.
 * ============================================================================ */
 /* 라인 ~579 부근: split_hi_lo_20 수정 */
static bool split_hi_lo_20(int64_t val, int line_no, const char* ctx,
    uint32_t* out_uimm20, int32_t* out_lo12) {
    /* 32비트 범위(-2147483648 ~ 4294967295)의 값을 32비트 부호 있는 정수로 해석 */
    if (val < -(1ll << 31) || val > 0xFFFFFFFFll) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s 값이 32비트 범위를 벗어났습니다 (%lld)", ctx, (long long)val);
        asm_error(line_no, buf);
        return false;
    }
    int64_t s32 = (int64_t)(int32_t)(uint32_t)(uint64_t)val;
    int64_t hi = (s32 + 0x800ll) >> 12;
    int64_t lo = s32 - (hi * 4096ll);

    if (lo < -2048ll || lo > 2047ll) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s 하위 즉시값 범위 초과 (lo=%lld)", ctx, (long long)lo);
        asm_error(line_no, buf);
        return false;
    }
    if (hi < -524288ll || hi > 524287ll) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s 상위 20비트 범위 초과 (hi=%lld)", ctx, (long long)hi);
        asm_error(line_no, buf);
        return false;
    }

    *out_uimm20 = (uint32_t)(((uint64_t)hi << 12) & 0xFFFFF000ull);
    *out_lo12 = (int32_t)lo;
    return true;
}

/* ============================================================================
 * 줄 전처리 및 토큰 분리
 * 반환값: 피연산자 개수 (mnemonic은 ops[0]에 들어감)
 * ============================================================================ */
static void strip_comment_and_trim(const char* src, char* dst, size_t dst_sz) {
    size_t j = 0;
    bool in_str = false;
    bool in_chr = false;
    bool esc = false;

    for (size_t i = 0; src[i] != '\0' && j + 1 < dst_sz; i++) {
        char c = src[i];
        if (esc) {
            dst[j++] = c;
            esc = false;
            continue;
        }
        if ((in_str || in_chr) && c == '\\') {
            dst[j++] = c;
            esc = true;
            continue;
        }
        if (!in_chr && c == '"') {
            in_str = !in_str;
            dst[j++] = c;
            continue;
        }
        if (!in_str && c == '\'') {
            in_chr = !in_chr;
            dst[j++] = c;
            continue;
        }
        if (!in_str && !in_chr && c == '#') {
            break; /* # 이후 줄 끝까지 주석 */
        }
        dst[j++] = c;
    }
    dst[j] = '\0';

    /* 앞뒤 공백 제거 */
    size_t start = 0;
    while (dst[start] && isspace((unsigned char)dst[start])) start++;
    size_t end = strlen(dst);
    while (end > start && isspace((unsigned char)dst[end - 1])) end--;

    memmove(dst, dst + start, end - start);
    dst[end - start] = '\0';
}

/* 라벨 유효성 검사: 영문자, _, . 로 시작하고 영문자, 숫자, _, . 만 허용 */
static bool is_valid_label_name(const char* s) {
    if (!s || s[0] == '\0') return false;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_' || s[0] == '.')) return false;
    for (size_t i = 1; s[i] != '\0'; i++) {
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '.')) return false;
    }
    return true;
}

/* 줄에서 선행 label: 을 추출하고 남은 문자열 포인터를 반환합니다.
 * 라벨이 없으면 NULL을 반환하고 *rest는 원래 trimmed를 가리킵니다. */
static char* extract_leading_label(char* trimmed, int line_no, char** rest) {
    *rest = trimmed;
    bool in_str = false;
    bool in_chr = false;
    bool esc = false;

    for (size_t i = 0; trimmed[i] != '\0'; i++) {
        char c = trimmed[i];
        if (esc) { esc = false; continue; }
        if ((in_str || in_chr) && c == '\\') { esc = true; continue; }
        if (!in_chr && c == '"') { in_str = !in_str; continue; }
        if (!in_str && c == '\'') { in_chr = !in_chr; continue; }
        if (!in_str && !in_chr && c == ':') {
            trimmed[i] = '\0';
            char* lbl = trimmed;
            /* lbl 앞뒤 공백 제거 */
            while (*lbl && isspace((unsigned char)*lbl)) lbl++;
            size_t l_len = strlen(lbl);
            while (l_len > 0 && isspace((unsigned char)lbl[l_len - 1])) {
                lbl[--l_len] = '\0';
            }
            if (!is_valid_label_name(lbl)) {
                char msg[160];
                snprintf(msg, sizeof(msg), "잘못된 라벨 이름 '%s'", lbl);
                asm_error(line_no, msg);
                return NULL;
            }
            char* after = trimmed + i + 1;
            while (*after && isspace((unsigned char)*after)) after++;
            *rest = after;
            return lbl;
        }
    }
    return NULL;
}

/* 명령어/지시어 이름과 쉼표 구분 피연산자들을 분리합니다.
 * 반환값: 피연산자 개수(성공 시 >= 0), 오류 시 -1.
 * out_mnem: 명령어 또는 지시어
 * out_ops[0..argc-1]: 각 피연산자(공백 제거됨) */
static int split_stmt_and_operands(const char* stmt, int line_no,
    char* out_mnem, size_t mnem_sz,
    char out_ops[MAX_TOKENS][MAX_LINE_LEN]) {
    const char* p = stmt;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '\0') return 0;

    size_t m_len = 0;
    while (*p && !isspace((unsigned char)*p)) {
        if (m_len + 1 < mnem_sz) out_mnem[m_len++] = *p;
        p++;
    }
    out_mnem[m_len] = '\0';

    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '\0') return 0;

    int argc = 0;
    bool in_str = false;
    bool in_chr = false;
    bool esc = false;
    size_t buf_i = 0;
    char cur[MAX_LINE_LEN];

    while (*p != '\0') {
        char c = *p++;
        if (esc) {
            if (buf_i + 1 < MAX_LINE_LEN) cur[buf_i++] = c;
            esc = false;
            continue;
        }
        if ((in_str || in_chr) && c == '\\') {
            if (buf_i + 1 < MAX_LINE_LEN) cur[buf_i++] = c;
            esc = true;
            continue;
        }
        if (!in_chr && c == '"') {
            in_str = !in_str;
            if (buf_i + 1 < MAX_LINE_LEN) cur[buf_i++] = c;
            continue;
        }
        if (!in_str && c == '\'') {
            in_chr = !in_chr;
            if (buf_i + 1 < MAX_LINE_LEN) cur[buf_i++] = c;
            continue;
        }
        if (!in_str && !in_chr && c == ',') {
            cur[buf_i] = '\0';
            /* 앞뒤 공백 제거 */
            char* s = cur;
            while (*s && isspace((unsigned char)*s)) s++;
            size_t sl = strlen(s);
            while (sl > 0 && isspace((unsigned char)s[sl - 1])) s[--sl] = '\0';
            if (sl == 0) {
                asm_error(line_no, "쉼표 사이에 빈 피연산자가 있습니다.");
                return -1;
            }
            if (argc >= MAX_TOKENS) {
                asm_error(line_no, "피연산자 개수가 최대 한도를 초과했습니다.");
                return -1;
            }
            strcpy(out_ops[argc++], s);
            buf_i = 0;
            continue;
        }
        if (buf_i + 1 < MAX_LINE_LEN) cur[buf_i++] = c;
    }

    if (in_str || in_chr) {
        asm_error(line_no, "닫히지 않은 문자열 또는 문자 리터럴이 있습니다.");
        return -1;
    }

    cur[buf_i] = '\0';
    char* s = cur;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t sl = strlen(s);
    while (sl > 0 && isspace((unsigned char)s[sl - 1])) s[--sl] = '\0';
    if (sl == 0) {
        asm_error(line_no, "후행 쉼표 뒤에 피연산자가 없습니다.");
        return -1;
    }
    if (argc >= MAX_TOKENS) {
        asm_error(line_no, "피연산자 개수가 최대 한도를 초과했습니다.");
        return -1;
    }
    strcpy(out_ops[argc++], s);
    return argc;
}

/* ============================================================================
 * 문자열 리터럴(.ascii / .asciz) 디코딩
 * ============================================================================ */
static bool decode_string_literal(const char* tok, int line_no,
    uint8_t** out_bytes, size_t* out_len) {
    size_t len = strlen(tok);
    if (len < 2 || tok[0] != '"' || tok[len - 1] != '"') {
        asm_error(line_no, "문자열 리터럴은 큰따옴표(\"\")로 감싸야 합니다.");
        return false;
    }
    uint8_t* buf = (uint8_t*)xmalloc(len);
    size_t idx = 0;
    for (size_t i = 1; i + 1 < len; i++) {
        char c = tok[i];
        if (c == '\\') {
            if (i + 1 >= len - 1) {
                free(buf);
                asm_error(line_no, "문자열 끝의 불완전한 이스케이프 시퀀스입니다.");
                return false;
            }
            char nx = tok[++i];
            switch (nx) {
            case 'b':  buf[idx++] = '\b'; break;
            case 'n':  buf[idx++] = '\n'; break;
            case 'r':  buf[idx++] = '\r'; break;
            case 't':  buf[idx++] = '\t'; break;
            case '0':  buf[idx++] = '\0'; break;
            case '\\': buf[idx++] = '\\'; break;
            case '"':  buf[idx++] = '"';  break;
            case 'x':
            case 'X': {
                if (i + 2 >= len - 1 ||
                    !isxdigit((unsigned char)tok[i + 1]) ||
                    !isxdigit((unsigned char)tok[i + 2])) {
                    free(buf);
                    asm_error(line_no, "잘못된 \\x 16진수 이스케이프 시퀀스입니다.");
                    return false;
                }
                char hex_str[3] = { tok[i + 1], tok[i + 2], '\0' };
                buf[idx++] = (uint8_t)strtoul(hex_str, NULL, 16);
                i += 2;
                break;
            }
            default:
                free(buf);
                asm_error(line_no, "지원하지 않는 이스케이프 문자입니다.");
                return false;
            }
        }
        else {
            buf[idx++] = (uint8_t)c;
        }
    }
    *out_bytes = buf;
    *out_len = idx;
    return true;
}

/* ============================================================================
 * 기본 명령어 단일 인코딩 및 출력 기록
 * ============================================================================ */
static void emit_base_word(uint32_t word, uint32_t addr, const char* expanded_desc,
    bool is_pass2) {
    if (g_cur_sec != SEC_TEXT) return;
    if (!is_pass2) {
        g_sec[SEC_TEXT].offset += 4;
        return;
    }
    sec_emit_u32_le(&g_sec[SEC_TEXT], word);
    g_sec[SEC_TEXT].offset += 4;
    if (g_lst_fp && expanded_desc) {
        fprintf(g_lst_fp, "  0x%08X: 0x%08X    %s\n", addr, word, expanded_desc);
    }
}

/* 기본 명령어 1개를 검증하고 인코딩합니다.
 * is_pass2가 false면 범위/피연산자 형식 검사 및 크기(4바이트)만 진행합니다. */
static bool process_base_inst(const BaseInstSpec* spec,
    char ops[MAX_TOKENS][MAX_LINE_LEN], int argc,
    int line_no, bool is_pass2,
    const char* lst_label_for_first) {
    if (g_cur_sec != SEC_TEXT) {
        asm_error(line_no, "명령어는 .text 영역에서만 사용할 수 있습니다.");
        return false;
    }

    uint32_t pc = current_pc();
    uint32_t word = 0;
    char desc[256];
    desc[0] = '\0';

    switch (spec->fmt) {
    case FMT_R: {
        if (argc != 3) {
            asm_error(line_no, "R-type 명령어는 피연산자 3개(rd, rs1, rs2)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        int rs1 = parse_register(ops[1]);
        int rs2 = parse_register(ops[2]);
        if (rd < 0 || rs1 < 0 || rs2 < 0) {
            asm_error(line_no, "R-type 명령어에 잘못된 레지스터가 있습니다.");
            return false;
        }
        word = encode_r(spec->opcode, spec->funct3, spec->funct7,
            (uint32_t)rd, (uint32_t)rs1, (uint32_t)rs2);
        snprintf(desc, sizeof(desc), "%s x%d, x%d, x%d", spec->name, rd, rs1, rs2);
        break;
    }

    case FMT_I: {
        if (argc != 3) {
            asm_error(line_no, "I-type 명령어는 피연산자 3개(rd, rs1, imm)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        int rs1 = parse_register(ops[1]);
        if (rd < 0 || rs1 < 0) {
            asm_error(line_no, "I-type 명령어에 잘못된 레지스터가 있습니다.");
            return false;
        }
        int64_t imm = 0;
        bool resolved = false;
        if (!eval_value(ops[2], line_no, is_pass2, &imm, &resolved)) return false;
        if ((!is_pass2 && resolved) || is_pass2) {
            if (imm < -2048ll || imm > 2047ll) {
                asm_error(line_no, "I-type 즉시값 범위 초과 (-2048 ~ 2047)");
                return false;
            }
        }
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)rs1, (int32_t)imm);
        snprintf(desc, sizeof(desc), "%s x%d, x%d, %lld", spec->name, rd, rs1, (long long)imm);
        break;
    }

    case FMT_I_SHAMT: {
        if (argc != 3) {
            asm_error(line_no, "시프트 명령어는 피연산자 3개(rd, rs1, shamt)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        int rs1 = parse_register(ops[1]);
        if (rd < 0 || rs1 < 0) {
            asm_error(line_no, "시프트 명령어에 잘못된 레지스터가 있습니다.");
            return false;
        }
        int64_t shamt = 0;
        bool resolved = false;
        if (!eval_value(ops[2], line_no, is_pass2, &shamt, &resolved)) return false;
        if ((!is_pass2 && resolved) || is_pass2) {
            if (shamt < 0 || shamt > 31) {
                asm_error(line_no, "시프트 양(shamt) 범위 초과 (0 ~ 31)");
                return false;
            }
        }
        uint32_t imm12 = ((spec->funct7 & 0x7Fu) << 5) | ((uint32_t)shamt & 0x1Fu);
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)rs1, (int32_t)imm12);
        snprintf(desc, sizeof(desc), "%s x%d, x%d, %lld", spec->name, rd, rs1, (long long)shamt);
        break;
    }

    case FMT_I_LOAD: {
        if (argc != 2) {
            asm_error(line_no, "로드 명령어는 피연산자 2개(rd, offset(rs1))가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        if (rd < 0) {
            asm_error(line_no, "로드 명령어에 잘못된 목적지 레지스터가 있습니다.");
            return false;
        }
        int64_t imm = 0;
        int rs1 = 0;
        if (!parse_mem_operand(ops[1], line_no, is_pass2, &imm, &rs1)) return false;
        if (is_pass2 && (imm < -2048ll || imm > 2047ll)) {
            asm_error(line_no, "로드 메모리 오프셋 범위 초과 (-2048 ~ 2047)");
            return false;
        }
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)rs1, (int32_t)imm);
        snprintf(desc, sizeof(desc), "%s x%d, %lld(x%d)", spec->name, rd, (long long)imm, rs1);
        break;
    }

    case FMT_I_JALR: {
        int rd = 0, rs1 = 0;
        int64_t imm = 0;
        if (argc == 2) {
            /* jalr rd, rs1 -> imm=0 */
            rd = parse_register(ops[0]);
            rs1 = parse_register(ops[1]);
            if (rd < 0 || rs1 < 0) {
                asm_error(line_no, "jalr 레지스터가 잘못되었습니다.");
                return false;
            }
            imm = 0;
        }
        else if (argc == 3) {
            /* jalr rd, rs1, imm */
            rd = parse_register(ops[0]);
            rs1 = parse_register(ops[1]);
            if (rd < 0 || rs1 < 0) {
                asm_error(line_no, "jalr 레지스터가 잘못되었습니다.");
                return false;
            }
            bool resolved = false;
            if (!eval_value(ops[2], line_no, is_pass2, &imm, &resolved)) return false;
        }
        else {
            asm_error(line_no, "jalr 피연산자 개수가 잘못되었습니다.");
            return false;
        }
        if (is_pass2 && (imm < -2048ll || imm > 2047ll)) {
            asm_error(line_no, "jalr 오프셋 범위 초과 (-2048 ~ 2047)");
            return false;
        }
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)rs1, (int32_t)imm);
        snprintf(desc, sizeof(desc), "jalr x%d, x%d, %lld", rd, rs1, (long long)imm);
        break;
    }

    case FMT_S: {
        if (argc != 2) {
            asm_error(line_no, "저장 명령어는 피연산자 2개(rs2, offset(rs1))가 필요합니다.");
            return false;
        }
        int rs2 = parse_register(ops[0]);
        if (rs2 < 0) {
            asm_error(line_no, "저장 명령어에 잘못된 소스 레지스터가 있습니다.");
            return false;
        }
        int64_t imm = 0;
        int rs1 = 0;
        if (!parse_mem_operand(ops[1], line_no, is_pass2, &imm, &rs1)) return false;
        if (is_pass2 && (imm < -2048ll || imm > 2047ll)) {
            asm_error(line_no, "저장 메모리 오프셋 범위 초과 (-2048 ~ 2047)");
            return false;
        }
        word = encode_s(spec->opcode, spec->funct3,
            (uint32_t)rs1, (uint32_t)rs2, (int32_t)imm);
        snprintf(desc, sizeof(desc), "%s x%d, %lld(x%d)", spec->name, rs2, (long long)imm, rs1);
        break;
    }

    case FMT_B: {
        if (argc != 3) {
            asm_error(line_no, "분기 명령어는 피연산자 3개(rs1, rs2, target)가 필요합니다.");
            return false;
        }
        int rs1 = parse_register(ops[0]);
        int rs2 = parse_register(ops[1]);
        if (rs1 < 0 || rs2 < 0) {
            asm_error(line_no, "분기 명령어에 잘못된 레지스터가 있습니다.");
            return false;
        }
        int64_t target = 0;
        bool resolved = false;
        if (!eval_value(ops[2], line_no, is_pass2, &target, &resolved)) return false;

        int64_t off = target - (int64_t)pc;
        if (is_pass2) {
            if ((off & 1ll) != 0) {
                asm_error(line_no, "분기 오프셋이 홀수(2바이트 미정렬)입니다.");
                return false;
            }
            if (off < -4096ll || off > 4094ll) {
                asm_error(line_no, "분기 오프셋 범위 초과 (±4KiB)");
                return false;
            }
        }
        word = encode_b(spec->opcode, spec->funct3,
            (uint32_t)rs1, (uint32_t)rs2, (int32_t)off);
        snprintf(desc, sizeof(desc), "%s x%d, x%d, %lld", spec->name, rs1, rs2, (long long)off);
        break;
    }

    case FMT_U: {
        if (argc != 2) {
            asm_error(line_no, "U-type 명령어는 피연산자 2개(rd, imm20)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        if (rd < 0) {
            asm_error(line_no, "U-type 명령어에 잘못된 레지스터가 있습니다.");
            return false;
        }
        int64_t imm = 0;
        bool resolved = false;
        if (!eval_value(ops[1], line_no, is_pass2, &imm, &resolved)) return false;

        /* 상위 20비트 값 허용 형태:
         * 1) 0..0xFFFFF 범위의 정수 -> << 12
         * 2) 하위 12비트가 0인 32비트 값 (예: 0x12345000) -> 그대로 상위 20비트 사용 */
        uint32_t uimm20 = 0;
        if (imm >= 0 && imm <= 0xFFFFFll) {
            uimm20 = ((uint32_t)imm) << 12;
        }
        else if (((uint64_t)imm & 0xFFFull) == 0 &&
            imm >= -(1ll << 31) && imm <= 0xFFFFFFFFll) {
            uimm20 = (uint32_t)((uint64_t)imm & 0xFFFFF000ull);
        }
        else if ((!is_pass2 && resolved) || is_pass2) {
            asm_error(line_no, "U-type 상위 즉시값 범위가 올바르지 않습니다.");
            return false;
        }
        word = encode_u(spec->opcode, (uint32_t)rd, uimm20);
        snprintf(desc, sizeof(desc), "%s x%d, 0x%X", spec->name, rd, uimm20 >> 12);
        break;
    }

    case FMT_J: {
        int rd = 0;
        int64_t target = 0;
        if (argc == 1) {
            rd = 1; /* ra */
            bool resolved = false;
            if (!eval_value(ops[0], line_no, is_pass2, &target, &resolved)) return false;
        }
        else if (argc == 2) {
            rd = parse_register(ops[0]);
            if (rd < 0) {
                asm_error(line_no, "jal 목적지 레지스터가 잘못되었습니다.");
                return false;
            }
            bool resolved = false;
            if (!eval_value(ops[1], line_no, is_pass2, &target, &resolved)) return false;
        }
        else {
            asm_error(line_no, "jal 피연산자 개수가 잘못되었습니다.");
            return false;
        }
        int64_t off = target - (int64_t)pc;
        if (is_pass2) {
            if ((off & 1ll) != 0) {
                asm_error(line_no, "jal 오프셋이 홀수(2바이트 미정렬)입니다.");
                return false;
            }
            /* RV32 J-type: 21비트 부호 있는 오프셋 (-1MiB ~ +1MiB-2) */
            if (off < -(1ll << 20) || off >((1ll << 20) - 2ll)) {
                asm_error(line_no, "jal 점프 오프셋 범위 초과 (±1MiB)");
                return false;
            }
        }
        word = encode_j(spec->opcode, (uint32_t)rd, (int32_t)off);
        snprintf(desc, sizeof(desc), "jal x%d, %lld", rd, (long long)off);
        break;
    }

    case FMT_SYS: {
        if (strcmp(spec->name, "fence") == 0) {
            if (argc > 2) {
                asm_error(line_no, "fence 피연산자 개수가 너무 많습니다.");
                return false;
            }
            /* 간단히 iorw 기본 인코딩(0x033) 또는 0(pred/succ=0) 지원 */
            uint32_t imm12 = spec->imm12_fixed;
            if (argc == 0) imm12 = 0x033;
            word = encode_i(spec->opcode, spec->funct3, 0, 0, (int32_t)imm12);
            snprintf(desc, sizeof(desc), "%s", spec->name);
        }
        else {
            if (argc != 0) {
                asm_error(line_no, "시스템 명령어는 피연산자가 없습니다.");
                return false;
            }
            word = encode_i(spec->opcode, spec->funct3, 0, 0, (int32_t)spec->imm12_fixed);
            snprintf(desc, sizeof(desc), "%s", spec->name);
        }
        break;
    }

    case FMT_CSR_REG: {
        if (argc != 3) {
            asm_error(line_no, "CSR 레지스터 명령어는 피연산자 3개(rd, csr, rs1)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        uint32_t csr = 0;
        int rs1 = parse_register(ops[2]);
        if (rd < 0 || rs1 < 0) {
            asm_error(line_no, "CSR 명령어에 잘못된 일반 레지스터가 있습니다.");
            return false;
        }
        if (!parse_csr(ops[1], &csr)) {
            asm_error(line_no, "잘못된 CSR 이름 또는 주소입니다.");
            return false;
        }
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)rs1, (int32_t)csr);
        snprintf(desc, sizeof(desc), "%s x%d, 0x%X, x%d", spec->name, rd, csr, rs1);
        break;
    }

    case FMT_CSR_IMM: {
        if (argc != 3) {
            asm_error(line_no, "CSR 즉시값 명령어는 피연산자 3개(rd, csr, uimm5)가 필요합니다.");
            return false;
        }
        int rd = parse_register(ops[0]);
        uint32_t csr = 0;
        if (rd < 0) {
            asm_error(line_no, "CSR 즉시값 명령어에 잘못된 목적지 레지스터가 있습니다.");
            return false;
        }
        if (!parse_csr(ops[1], &csr)) {
            asm_error(line_no, "잘못된 CSR 이름 또는 주소입니다.");
            return false;
        }
        int64_t uimm = 0;
        bool resolved = false;
        if (!eval_value(ops[2], line_no, is_pass2, &uimm, &resolved)) return false;
        if ((!is_pass2 && resolved) || is_pass2) {
            if (uimm < 0 || uimm > 31) {
                asm_error(line_no, "CSR 즉시값 범위 초과 (0 ~ 31)");
                return false;
            }
        }
        word = encode_i(spec->opcode, spec->funct3,
            (uint32_t)rd, (uint32_t)uimm, (int32_t)csr);
        snprintf(desc, sizeof(desc), "%s x%d, 0x%X, %lld", spec->name, rd, csr, (long long)uimm);
        break;
    }
    }

    if (is_pass2 && g_lst_fp && lst_label_for_first) {
        fprintf(g_lst_fp, "  0x%08X: 0x%08X    %s   # %s\n",
            pc, word, desc, lst_label_for_first);
        emit_base_word(word, pc, NULL, is_pass2);
    }
    else {
        emit_base_word(word, pc, is_pass2 ? desc : NULL, is_pass2);
    }
    return true;
}

/* ============================================================================
 * 가상 명령어(21개 목록) 처리
 * ============================================================================ */
static bool process_pseudo_inst(const char* mnem,
    char ops[MAX_TOKENS][MAX_LINE_LEN], int argc,
    int line_no, bool is_pass2,
    const char* orig_line) {
    if (g_cur_sec != SEC_TEXT) {
        asm_error(line_no, "명령어는 .text 영역에서만 사용할 수 있습니다.");
        return false;
    }

    if (is_pass2 && g_lst_fp && orig_line) {
        fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
    }

    char p_ops[MAX_TOKENS][MAX_LINE_LEN];
    const BaseInstSpec* bi = NULL;

    /* 1. li rd, imm */
/* 라인 ~795 부근: process_pseudo_inst 내 "li" 블록 수정 */
    if (strcmp(mnem, "li") == 0) {
        if (argc != 2) {
            asm_error(line_no, "li 피연산자 개수가 잘못되었습니다. (li rd, imm)");
            return false;
        }
        int rd = parse_register(ops[0]);
        if (rd < 0) {
            asm_error(line_no, "li 대상 레지스터가 잘못되었습니다.");
            return false;
        }
        int64_t raw_imm = 0;
        bool resolved = false;
        if (!eval_value(ops[1], line_no, is_pass2, &raw_imm, &resolved)) return false;

        if ((!is_pass2 && resolved) || is_pass2) {
            if (raw_imm < -(1ll << 31) || raw_imm > 0xFFFFFFFFll) {
                asm_error(line_no, "li 즉시값이 32비트 범위를 벗어났습니다.");
                return false;
            }
        }

        int64_t imm = (int64_t)(int32_t)(uint32_t)(uint64_t)raw_imm;
        bool use_short = (imm >= -2048ll && imm <= 2047ll);
        if (!is_pass2 && !resolved) {
            use_short = false;
        }
        else {
            uint32_t uimm20 = 0;
            int32_t lo12 = 0;
            if (!split_hi_lo_20(imm, line_no, "li", &uimm20, &lo12)) return false;

            bi = find_base_inst("lui");
            snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
            snprintf(p_ops[1], MAX_LINE_LEN, "0x%X", uimm20 >> 12);
            if (!process_base_inst(bi, p_ops, 2, line_no, is_pass2, NULL)) return false;

            bi = find_base_inst("addi");
            snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
            snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rd);
            snprintf(p_ops[2], MAX_LINE_LEN, "%d", lo12);
            return process_base_inst(bi, p_ops, 3, line_no, is_pass2, NULL);
        }
    }

    /* 2. la rd, symbol -> auipc + addi (항상 8바이트) */
    if (strcmp(mnem, "la") == 0) {
        if (argc != 2) {
            asm_error(line_no, "la 피연산자 개수가 잘못되었습니다. (la rd, symbol)");
            return false;
        }
        int rd = parse_register(ops[0]);
        if (rd < 0) {
            asm_error(line_no, "la 대상 레지스터가 잘못되었습니다.");
            return false;
        }
        uint32_t pc = current_pc();
        int64_t sym_addr = 0;
        bool resolved = false;
        if (!eval_value(ops[1], line_no, is_pass2, &sym_addr, &resolved)) return false;

        uint32_t uimm20 = 0;
        int32_t lo12 = 0;
        if (is_pass2 || resolved) {
            int64_t delta = sym_addr - (int64_t)pc;
            if (!split_hi_lo_20(delta, line_no, "la", &uimm20, &lo12)) return false;
        }

        bi = find_base_inst("auipc");
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "0x%X", uimm20 >> 12);
        if (!process_base_inst(bi, p_ops, 2, line_no, is_pass2, NULL)) return false;

        bi = find_base_inst("addi");
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[2], MAX_LINE_LEN, "%d", lo12);
        return process_base_inst(bi, p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 3. mv rd, rs -> addi rd, rs, 0 */
    if (strcmp(mnem, "mv") == 0) {
        if (argc != 2) { asm_error(line_no, "mv는 피연산자 2개가 필요합니다."); return false; }
        int rd = parse_register(ops[0]), rs = parse_register(ops[1]);
        if (rd < 0 || rs < 0) { asm_error(line_no, "mv 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[2], MAX_LINE_LEN, "0");
        return process_base_inst(find_base_inst("addi"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 4. nop -> addi x0, x0, 0 */
    if (strcmp(mnem, "nop") == 0) {
        if (argc != 0) { asm_error(line_no, "nop는 피연산자가 없습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "x0");
        snprintf(p_ops[2], MAX_LINE_LEN, "0");
        return process_base_inst(find_base_inst("addi"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 5. not rd, rs -> xori rd, rs, -1 */
    if (strcmp(mnem, "not") == 0) {
        if (argc != 2) { asm_error(line_no, "not은 피연산자 2개가 필요합니다."); return false; }
        int rd = parse_register(ops[0]), rs = parse_register(ops[1]);
        if (rd < 0 || rs < 0) { asm_error(line_no, "not 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[2], MAX_LINE_LEN, "-1");
        return process_base_inst(find_base_inst("xori"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 6. neg rd, rs -> sub rd, x0, rs */
    if (strcmp(mnem, "neg") == 0) {
        if (argc != 2) { asm_error(line_no, "neg는 피연산자 2개가 필요합니다."); return false; }
        int rd = parse_register(ops[0]), rs = parse_register(ops[1]);
        if (rd < 0 || rs < 0) { asm_error(line_no, "neg 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "x0");
        snprintf(p_ops[2], MAX_LINE_LEN, "x%d", rs);
        return process_base_inst(find_base_inst("sub"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 7. j label -> jal x0, label */
    if (strcmp(mnem, "j") == 0) {
        if (argc != 1) { asm_error(line_no, "j는 피연산자 1개가 필요합니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[0]);
        return process_base_inst(find_base_inst("jal"), p_ops, 2, line_no, is_pass2, NULL);
    }

    /* 8. jr rs -> jalr x0, rs, 0 */
    if (strcmp(mnem, "jr") == 0) {
        if (argc != 1) { asm_error(line_no, "jr는 피연산자 1개가 필요합니다."); return false; }
        int rs = parse_register(ops[0]);
        if (rs < 0) { asm_error(line_no, "jr 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[2], MAX_LINE_LEN, "0");
        return process_base_inst(find_base_inst("jalr"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 9. jal label -> jal ra, label  (10. call label -> jal ra, label) */
    if (strcmp(mnem, "jal") == 0 || strcmp(mnem, "call") == 0) {
        if (argc != 1) { asm_error(line_no, "jal/call은 레이블 피연산자 1개가 필요합니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "ra");
        snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[0]);
        return process_base_inst(find_base_inst("jal"), p_ops, 2, line_no, is_pass2, NULL);
    }

    /* 11. ret -> jalr x0, ra, 0 */
    if (strcmp(mnem, "ret") == 0) {
        if (argc != 0) { asm_error(line_no, "ret는 피연산자가 없습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "ra");
        snprintf(p_ops[2], MAX_LINE_LEN, "0");
        return process_base_inst(find_base_inst("jalr"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 12. beqz rs, L -> beq rs, x0, L */
    if (strcmp(mnem, "beqz") == 0) {
        if (argc != 2) { asm_error(line_no, "beqz는 피연산자 2개가 필요합니다."); return false; }
        int rs = parse_register(ops[0]);
        if (rs < 0) { asm_error(line_no, "beqz 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[1], MAX_LINE_LEN, "x0");
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[1]);
        return process_base_inst(find_base_inst("beq"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 13. bnez rs, L -> bne rs, x0, L */
    if (strcmp(mnem, "bnez") == 0) {
        if (argc != 2) { asm_error(line_no, "bnez는 피연산자 2개가 필요합니다."); return false; }
        int rs = parse_register(ops[0]);
        if (rs < 0) { asm_error(line_no, "bnez 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[1], MAX_LINE_LEN, "x0");
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[1]);
        return process_base_inst(find_base_inst("bne"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 14~17. bgt, ble, bgtu, bleu */
    if (strcmp(mnem, "bgt") == 0 || strcmp(mnem, "ble") == 0 ||
        strcmp(mnem, "bgtu") == 0 || strcmp(mnem, "bleu") == 0) {
        if (argc != 3) { asm_error(line_no, "조건 분기 가상 명령어는 피연산자 3개가 필요합니다."); return false; }
        int a = parse_register(ops[0]), b = parse_register(ops[1]);
        if (a < 0 || b < 0) { asm_error(line_no, "조건 분기 레지스터가 잘못되었습니다."); return false; }
        const char* base_mnem = NULL;
        if (strcmp(mnem, "bgt") == 0) base_mnem = "blt";
        else if (strcmp(mnem, "ble") == 0) base_mnem = "bge";
        else if (strcmp(mnem, "bgtu") == 0) base_mnem = "bltu";
        else base_mnem = "bgeu";
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", b);
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", a);
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[2]);
        return process_base_inst(find_base_inst(base_mnem), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 추가: bgtz rs, L -> blt x0, rs, L */
    if (strcmp(mnem, "bgtz") == 0) {
        if (argc != 2) { asm_error(line_no, "bgtz는 피연산자 2개가 필요합니다."); return false; }
        int rs = parse_register(ops[0]);
        if (rs < 0) { asm_error(line_no, "bgtz 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[1]);
        return process_base_inst(find_base_inst("blt"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 추가: bltz rs, L -> blt rs, x0, L */
    if (strcmp(mnem, "bltz") == 0) {
        if (argc != 2) { asm_error(line_no, "bltz는 피연산자 2개가 필요합니다."); return false; }
        int rs = parse_register(ops[0]);
        if (rs < 0) { asm_error(line_no, "bltz 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rs);
        snprintf(p_ops[1], MAX_LINE_LEN, "x0");
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[1]);
        return process_base_inst(find_base_inst("blt"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 18. csrr rd, csr -> csrrs rd, csr, x0 */
    if (strcmp(mnem, "csrr") == 0) {
        if (argc != 2) { asm_error(line_no, "csrr은 피연산자 2개가 필요합니다."); return false; }
        int rd = parse_register(ops[0]);
        if (rd < 0) { asm_error(line_no, "csrr 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
        snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[1]);
        snprintf(p_ops[2], MAX_LINE_LEN, "x0");
        return process_base_inst(find_base_inst("csrrs"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 19. csrw csr, rs -> csrrw x0, csr, rs */
    if (strcmp(mnem, "csrw") == 0) {
        if (argc != 2) { asm_error(line_no, "csrw는 피연산자 2개가 필요합니다."); return false; }
        int rs = parse_register(ops[1]);
        if (rs < 0) { asm_error(line_no, "csrw 레지스터가 잘못되었습니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[0]);
        snprintf(p_ops[2], MAX_LINE_LEN, "x%d", rs);
        return process_base_inst(find_base_inst("csrrw"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 20. csrsi csr, imm -> csrrsi x0, csr, imm */
    if (strcmp(mnem, "csrsi") == 0) {
        if (argc != 2) { asm_error(line_no, "csrsi는 피연산자 2개가 필요합니다."); return false; }
        snprintf(p_ops[0], MAX_LINE_LEN, "x0");
        snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[0]);
        snprintf(p_ops[2], MAX_LINE_LEN, "%s", ops[1]);
        return process_base_inst(find_base_inst("csrrsi"), p_ops, 3, line_no, is_pass2, NULL);
    }

    /* 21. csrci csr, imm -> csrrci x0, csr, imm */
    /* 추가: csrs csr, rs1 (2개 인자 -> csrrs x0, csr, rs1) 또는 csrs rd, csr, rs1 (3개 인자 -> csrrs rd, csr, rs1) */
    if (strcmp(mnem, "csrs") == 0) {
        if (argc == 2) {
            int rs = parse_register(ops[1]);
            if (rs < 0) {
                asm_error(line_no, "csrs 소스 레지스터가 잘못되었습니다.");
                return false;
            }
            snprintf(p_ops[0], MAX_LINE_LEN, "x0");
            snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[0]);
            snprintf(p_ops[2], MAX_LINE_LEN, "x%d", rs);
            return process_base_inst(find_base_inst("csrrs"), p_ops, 3, line_no, is_pass2, NULL);
        }
        else if (argc == 3) {
            int rd = parse_register(ops[0]);
            int rs = parse_register(ops[2]);
            if (rd < 0 || rs < 0) {
                asm_error(line_no, "csrs 레지스터가 잘못되었습니다.");
                return false;
            }
            snprintf(p_ops[0], MAX_LINE_LEN, "x%d", rd);
            snprintf(p_ops[1], MAX_LINE_LEN, "%s", ops[1]);
            snprintf(p_ops[2], MAX_LINE_LEN, "x%d", rs);
            return process_base_inst(find_base_inst("csrrs"), p_ops, 3, line_no, is_pass2, NULL);
        }
        else {
            asm_error(line_no, "csrs 피연산자 개수가 잘못되었습니다. (csrs csr, rs1 또는 csrs rd, csr, rs1)");
            return false;
        }
    }

    return false; /* 가상 명령어 아님 */
}

static bool is_pseudo_mnemonic(const char* mnem) {
    static const char* pseudos[] = {
        "li", "la", "mv", "nop", "not", "neg",
        "j", "jr", "jal", "call", "ret",
        "beqz", "bnez", "bgt", "ble", "bgtu", "bleu", "bgtz", "bltz",
        "csrr", "csrw", "csrsi", "csrci", "csrs"
    };
    for (size_t i = 0; i < sizeof(pseudos) / sizeof(pseudos[0]); i++) {
        if (strcmp(mnem, pseudos[i]) == 0) return true;
    }
    return false;
}

/* ============================================================================
 * 지시어 처리
 * ============================================================================ */
static bool process_directive(const char* dir,
    char ops[MAX_TOKENS][MAX_LINE_LEN], int argc,
    int line_no, bool is_pass2,
    const char* orig_line) {
    if (strcmp(dir, ".text") == 0) {
        if (argc != 0) { asm_error(line_no, ".text는 피연산자가 없습니다."); return false; }
        g_cur_sec = SEC_TEXT;
        if (is_pass2 && g_lst_fp) fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        return true;
    }
    if (strcmp(dir, ".data") == 0) {
        if (argc != 0) { asm_error(line_no, ".data는 피연산자가 없습니다."); return false; }
        g_cur_sec = SEC_DATA;
        if (is_pass2 && g_lst_fp) fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        return true;
    }
    if (strcmp(dir, ".bss") == 0) {
        if (argc != 0) { asm_error(line_no, ".bss는 피연산자가 없습니다."); return false; }
        g_cur_sec = SEC_BSS;
        if (is_pass2 && g_lst_fp) fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        return true;
    }

    if (strcmp(dir, ".globl") == 0 || strcmp(dir, ".global") == 0) {
        if (argc < 1) { asm_error(line_no, ".globl/.global에 심볼 이름이 필요합니다."); return false; }
        for (int i = 0; i < argc; i++) {
            if (!is_valid_label_name(ops[i])) {
                asm_error(line_no, "잘못된 전역 심볼 이름입니다.");
                return false;
            }
            Symbol* s = get_or_create_symbol(ops[i]);
            s->is_global = true;
        }
        if (is_pass2 && g_lst_fp) fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        return true;
    }

    if (strcmp(dir, ".equ") == 0) {
        if (argc != 2) { asm_error(line_no, ".equ는 '이름, 값' 형태여야 합니다."); return false; }
        if (!is_valid_label_name(ops[0])) {
            asm_error(line_no, ".equ 심볼 이름이 올바르지 않습니다.");
            return false;
        }
        Symbol* s = get_or_create_symbol(ops[0]);
        if (!is_pass2) {
            if (s->defined) {
                char msg[160];
                snprintf(msg, sizeof(msg), "'%s' 심볼이 중복 정의(.equ 재정의)되었습니다.", ops[0]);
                asm_error(line_no, msg);
                return false;
            }
            int64_t val = 0;
            bool resolved = false;
            if (!eval_value(ops[1], line_no, false, &val, &resolved)) return false;
            s->value = val;
            s->sec = SEC_ABS;
            s->defined = true;
            s->is_equ = true;
        }
        else {
            if (g_lst_fp) fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        }
        return true;
    }

    if (strcmp(dir, ".align") == 0) {
        if (argc != 1) { asm_error(line_no, ".align은 정렬 지수 k 1개가 필요합니다."); return false; }
        int64_t k = 0;
        if (!parse_number_literal(ops[0], &k) || k < 0 || k > 20) {
            asm_error(line_no, ".align 값이 올바르지 않습니다 (0 ~ 20).");
            return false;
        }
        uint32_t align_bytes = 1u << (uint32_t)k;
        uint32_t aligned_off = align_up_u32(g_sec[g_cur_sec].offset, align_bytes);
        if (is_pass2) {
            if (g_cur_sec == SEC_TEXT || g_cur_sec == SEC_DATA) {
                sec_pad_to_align(&g_sec[g_cur_sec], align_bytes);
            }
            if (g_lst_fp) {
                fprintf(g_lst_fp, "[0x%08X] %s (align %uB)\n",
                    current_pc(), orig_line, align_bytes);
            }
        }
        g_sec[g_cur_sec].offset = aligned_off;
        return true;
    }

    if (strcmp(dir, ".space") == 0) {
        if (argc != 1) { asm_error(line_no, ".space는 바이트 크기 1개가 필요합니다."); return false; }
        int64_t n = 0;
        if (!eval_value(ops[0], line_no, is_pass2, &n, NULL) || n < 0) {
            asm_error(line_no, ".space 크기가 올바르지 않습니다.");
            return false;
        }
        if (is_pass2) {
            if (g_lst_fp) {
                fprintf(g_lst_fp, "[0x%08X] %s (%lld bytes)\n",
                    current_pc(), orig_line, (long long)n);
            }
            if (g_cur_sec == SEC_TEXT || g_cur_sec == SEC_DATA) {
                for (int64_t i = 0; i < n; i++) {
                    sec_emit_byte(&g_sec[g_cur_sec], 0x00);
                }
            }
        }
        g_sec[g_cur_sec].offset += (uint32_t)n;
        return true;
    }

    /* 아래 지시어들은 초기값을 기록하므로 .bss에서는 금지 */
    if (g_cur_sec == SEC_BSS) {
        char msg[160];
        snprintf(msg, sizeof(msg), ".bss 영역에서는 '%s' 지시어를 사용할 수 없습니다 (.space만 허용).", dir);
        asm_error(line_no, msg);
        return false;
    }

    if (strcmp(dir, ".byte") == 0) {
        if (argc < 1) { asm_error(line_no, ".byte에 값이 1개 이상 필요합니다."); return false; }
        if (is_pass2 && g_lst_fp) {
            fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        }
        for (int i = 0; i < argc; i++) {
            int64_t v = 0;
            bool resolved = false;
            if (!eval_value(ops[i], line_no, is_pass2, &v, &resolved)) return false;
            if ((!is_pass2 && resolved) || is_pass2) {
                if (v < -128ll || v > 255ll) {
                    asm_error(line_no, ".byte 값 범위 초과 (-128 ~ 255)");
                    return false;
                }
            }
            if (is_pass2) {
                uint8_t b = (uint8_t)((uint64_t)v & 0xFFu);
                sec_emit_byte(&g_sec[g_cur_sec], b);
                if (g_lst_fp) fprintf(g_lst_fp, "  0x%08X: 0x%02X\n", current_pc(), b);
            }
            g_sec[g_cur_sec].offset += 1;
        }
        return true;
    }

    if (strcmp(dir, ".half") == 0) {
        if (argc < 1) { asm_error(line_no, ".half에 값이 1개 이상 필요합니다."); return false; }
        if (is_pass2 && g_lst_fp) {
            fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        }
        for (int i = 0; i < argc; i++) {
            int64_t v = 0;
            bool resolved = false;
            if (!eval_value(ops[i], line_no, is_pass2, &v, &resolved)) return false;
            if ((!is_pass2 && resolved) || is_pass2) {
                if (v < -32768ll || v > 65535ll) {
                    asm_error(line_no, ".half 값 범위 초과 (-32768 ~ 65535)");
                    return false;
                }
            }
            if (is_pass2) {
                uint16_t h = (uint16_t)((uint64_t)v & 0xFFFFu);
                sec_emit_u16_le(&g_sec[g_cur_sec], h);
                if (g_lst_fp) fprintf(g_lst_fp, "  0x%08X: 0x%04X\n", current_pc(), h);
            }
            g_sec[g_cur_sec].offset += 2;
        }
        return true;
    }

    if (strcmp(dir, ".word") == 0) {
        if (argc < 1) { asm_error(line_no, ".word에 값이 1개 이상 필요합니다."); return false; }
        if (is_pass2 && g_lst_fp) {
            fprintf(g_lst_fp, "[0x%08X] %s\n", current_pc(), orig_line);
        }
        for (int i = 0; i < argc; i++) {
            int64_t v = 0;
            bool resolved = false;
            if (!eval_value(ops[i], line_no, is_pass2, &v, &resolved)) return false;
            if ((!is_pass2 && resolved) || is_pass2) {
                if (v < -(1ll << 31) || v > 0xFFFFFFFFll) {
                    asm_error(line_no, ".word 값 범위 초과");
                    return false;
                }
            }
            if (is_pass2) {
                uint32_t w = (uint32_t)((uint64_t)v & 0xFFFFFFFFu);
                sec_emit_u32_le(&g_sec[g_cur_sec], w);
                if (g_lst_fp) fprintf(g_lst_fp, "  0x%08X: 0x%08X\n", current_pc(), w);
            }
            g_sec[g_cur_sec].offset += 4;
        }
        return true;
    }

    if (strcmp(dir, ".ascii") == 0 || strcmp(dir, ".asciz") == 0) {
        if (argc != 1) {
            asm_error(line_no, ".ascii/.asciz는 문자열 리터럴 1개가 필요합니다.");
            return false;
        }
        uint8_t* bytes = NULL;
        size_t len = 0;
        if (!decode_string_literal(ops[0], line_no, &bytes, &len)) return false;
        bool add_null = (strcmp(dir, ".asciz") == 0);
        size_t total = len + (add_null ? 1 : 0);

        if (is_pass2) {
            if (g_lst_fp) {
                fprintf(g_lst_fp, "[0x%08X] %s (%zu bytes)\n", current_pc(), orig_line, total);
            }
            for (size_t i = 0; i < len; i++) {
                sec_emit_byte(&g_sec[g_cur_sec], bytes[i]);
            }
            if (add_null) {
                sec_emit_byte(&g_sec[g_cur_sec], 0x00);
            }
        }
        free(bytes);
        g_sec[g_cur_sec].offset += (uint32_t)total;
        return true;
    }

    char msg[160];
    snprintf(msg, sizeof(msg), "알 수 없는 지시어 '%s'", dir);
    asm_error(line_no, msg);
    return false;
}

/* ============================================================================
 * Pass 1 및 Pass 2 실행
 * ============================================================================ */
static void run_pass(bool is_pass2) {
    /* 영역 카운터 초기화 (버퍼는 Pass 2에서 새로 채움) */
    g_cur_sec = SEC_TEXT;
    for (int i = 0; i < 3; i++) {
        g_sec[i].offset = 0;
        if (is_pass2) {
            g_sec[i].size = 0;
        }
    }

    char trimmed[MAX_LINE_LEN];
    char mnem[128];
    char ops[MAX_TOKENS][MAX_LINE_LEN];

    for (size_t i = 0; i < g_line_count; i++) {
        int line_no = g_lines[i].line_no;
        strip_comment_and_trim(g_lines[i].raw, trimmed, sizeof(trimmed));
        if (trimmed[0] == '\0') continue;

        char* stmt = NULL;
        char* lbl = extract_leading_label(trimmed, line_no, &stmt);

        if (lbl != NULL) {
            if (!is_pass2) {
                Symbol* s = get_or_create_symbol(lbl);
                if (s->defined) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "중복 라벨 정의: '%s'", lbl);
                    asm_error(line_no, msg);
                }
                else {
                    s->value = (int64_t)current_pc();
                    s->sec = g_cur_sec;
                    s->defined = true;
                }
            }
            else if (g_lst_fp) {
                fprintf(g_lst_fp, "  [LABEL] %s = 0x%08X\n", lbl, current_pc());
            }
        }

        if (!stmt || stmt[0] == '\0') continue;

        int argc = split_stmt_and_operands(stmt, line_no, mnem, sizeof(mnem), ops);
        if (argc < 0) continue;

        if (mnem[0] == '.') {
            process_directive(mnem, ops, argc, line_no, is_pass2, trimmed);
        }
        else if (is_pseudo_mnemonic(mnem)) {
            process_pseudo_inst(mnem, ops, argc, line_no, is_pass2, trimmed);
        }
        else {
            const BaseInstSpec* bi = find_base_inst(mnem);
            if (!bi) {
                char msg[160];
                snprintf(msg, sizeof(msg), "알 수 없는 명령어 '%s'", mnem);
                asm_error(line_no, msg);
            }
            else {
                process_base_inst(bi, ops, argc, line_no, is_pass2,
                    is_pass2 ? trimmed : NULL);
            }
        }
    }
}

/* ============================================================================
 * 출력 파일 생성 (.bin 및 .lst)
 * ============================================================================ */
static bool write_outputs(const char* bin_path, const char* lst_path) {
    /* .text 끝을 16바이트 정렬 패딩 */
    sec_pad_to_align(&g_sec[SEC_TEXT], 16);
    /* .data 끝을 16바이트 정렬 패딩 */
    sec_pad_to_align(&g_sec[SEC_DATA], 16);

    FILE* bin_fp = fopen(bin_path, "wb");
    if (!bin_fp) {
        fprintf(stderr, "오류: '%s' 파일을 열 수 없습니다.\n", bin_path);
        return false;
    }

    if (g_sec[SEC_TEXT].size > 0) {
        fwrite(g_sec[SEC_TEXT].buf, 1, g_sec[SEC_TEXT].size, bin_fp);
    }
    if (g_sec[SEC_DATA].size > 0) {
        fwrite(g_sec[SEC_DATA].buf, 1, g_sec[SEC_DATA].size, bin_fp);
    }
    fclose(bin_fp);

    /* .lst 출력 */
    if (lst_path) {
        g_lst_fp = fopen(lst_path, "w");
        if (g_lst_fp) {
            fprintf(g_lst_fp, "=== RV32IM Listing (%s) ===\n", g_input_path);
            fprintf(g_lst_fp, "Load Addr: 0x%08X | .text size: %zuB | .data size: %zuB\n\n",
                TEXT_BASE_ADDR, g_sec[SEC_TEXT].size, g_sec[SEC_DATA].size);
            fclose(g_lst_fp);
            g_lst_fp = fopen(lst_path, "a");
        }
    }

    if (g_lst_fp) {
        fprintf(g_lst_fp, "\n=== Symbol Table ===\n");
        fprintf(g_lst_fp, "%-24s %-12s %-4s %-4s\n", "SYMBOL", "ADDRESS", "SEC", "GLB");
        for (size_t i = 0; i < g_sym_count; i++) {
            char sec_ch = 'T';
            if (g_syms[i].sec == SEC_DATA) sec_ch = 'D';
            else if (g_syms[i].sec == SEC_BSS) sec_ch = 'B';
            else if (g_syms[i].sec == SEC_ABS) sec_ch = 'A';

            fprintf(g_lst_fp, "%-24s 0x%08llX   %-4c %-4c\n",
                g_syms[i].name,
                (unsigned long long)(uint64_t)g_syms[i].value,
                sec_ch,
                g_syms[i].is_global ? 'G' : '-');
        }
        fclose(g_lst_fp);
        g_lst_fp = NULL;
    }
    return true;
}

static void cleanup_all(void) {
    for (int i = 0; i < 3; i++) {
        free(g_sec[i].buf);
    }
    for (size_t i = 0; i < g_sym_count; i++) {
        free(g_syms[i].name);
    }
    free(g_syms);
    for (size_t i = 0; i < g_line_count; i++) {
        free(g_lines[i].raw);
    }
    free(g_lines);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "사용법: %s <input.s> [output.bin] [output.lst]\n", argv[0]);
        return EXIT_FAILURE;
    }

    g_input_path = argv[1];
    const char* bin_path = (argc >= 3) ? argv[2] : "prog.bin";
    const char* lst_path = (argc >= 4) ? argv[3] : "prog.lst";

    FILE* fp = fopen(g_input_path, "r");
    if (!fp) {
        fprintf(stderr, "오류: 입력 파일 '%s'을 열 수 없습니다.\n", g_input_path);
        return EXIT_FAILURE;
    }

    char buf[MAX_LINE_LEN];
    int line_no = 0;
    while (fgets(buf, sizeof(buf), fp) != NULL) {
        line_no++;
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            buf[--len] = '\0';
        }
        if (g_line_count + 1 > g_line_cap) {
            g_line_cap = (g_line_cap == 0) ? 256 : g_line_cap * 2;
            g_lines = (SourceLine*)xrealloc(g_lines, g_line_cap * sizeof(SourceLine));
        }
        g_lines[g_line_count].raw = xstrdup(buf);
        g_lines[g_line_count].line_no = line_no;
        g_line_count++;
    }
    fclose(fp);

    init_predefined_symbols();

    /* Pass 1: 주소 계산 및 심볼 정의 */
    run_pass(false);
    finalize_layout_symbols();

    if (g_error_count > 0) {
        fprintf(stderr, "Pass 1에서 총 %d개의 오류가 발생하여 빌드를 중단합니다.\n", g_error_count);
        cleanup_all();
        return EXIT_FAILURE;
    }

    /* Pass 2: 기계어 생성 및 리스팅 기록 */
    if (lst_path) {
        g_lst_fp = fopen(lst_path, "w");
        if (g_lst_fp) {
            fprintf(g_lst_fp, "=== RV32IM Assembly Listing: %s ===\n", g_input_path);
            fprintf(g_lst_fp, "Entry/Load Address: 0x%08X\n\n", TEXT_BASE_ADDR);
        }
    }

    run_pass(true);

    if (g_lst_fp) {
        fclose(g_lst_fp);
        g_lst_fp = NULL;
    }

    if (g_error_count > 0) {
        fprintf(stderr, "Pass 2에서 총 %d개의 오류가 발생하여 prog.bin을 생성하지 않습니다.\n", g_error_count);
        /* 기존에 남아 있을 수 있는 불완전 파일 제거 시도 */
        remove(bin_path);
        cleanup_all();
        return EXIT_FAILURE;
    }

    if (!write_outputs(bin_path, lst_path)) {
        cleanup_all();
        return EXIT_FAILURE;
    }

    printf("성공: '%s' 및 '%s' 생성 완료 (.text=%zuB, .data=%zuB)\n",
        bin_path, lst_path, g_sec[SEC_TEXT].size, g_sec[SEC_DATA].size);

    cleanup_all();
    return EXIT_SUCCESS;
}