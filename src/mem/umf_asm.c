/*
 * umf_asm.c — a small, self-contained x86-64 instruction encoder.
 *
 * See include/umf/umf_asm.h for the contract. This covers the practical subset
 * of x64 that trainer code caves need:
 *
 *   data-less : nop ret int3 leave cdq cqo pushfq popfq stc clc hlt ud2
 *   stack     : push/pop r64, push imm
 *   mov       : reg<-imm, reg<->reg, reg<->[mem], [mem]<-imm, movabs
 *   lea
 *   alu       : add sub and or xor cmp  (reg/mem/imm combinations)
 *   test      : reg,reg | mem,reg | r/m,imm
 *   unary     : inc dec neg not  (reg/mem)
 *   extend    : movzx movsx movsxd
 *   branch    : jmp call jcc (always rel32); jmp/call reg|[mem]
 *   sse scalar: movss movsd movaps movups addss subss mulss divss (+sd),
 *               comiss ucomiss comisd ucomisd
 *   data      : db dw dd dq  (hex-by-default byte lists; dq accepts a 0x value)
 *
 * Conventions:
 *   - instruction immediates are DECIMAL unless 0x-prefixed or trailing 'h',
 *     or written (float)N / (double)N for IEEE-754.
 *   - memory displacements are HEX by default (so [rbx+14] == [rbx+0x14]),
 *     matching how disassemblers print offsets.
 *   - db/dw/dd/dq numeric tokens are HEX by default.
 */
#include "umf/umf_asm.h"

#include <string.h>
#include <stdlib.h>
#include <ctype.h>

/* ── small output buffer ─────────────────────────────────────────────────── */
typedef struct { uint8_t* p; size_t cap; size_t n; int ok; } Buf;
static void emit(Buf* b, uint8_t v) { if (b->n < b->cap) b->p[b->n] = v; else b->ok = 0; b->n++; }
static void emit16(Buf* b, uint16_t v) { emit(b, (uint8_t)v); emit(b, (uint8_t)(v >> 8)); }
static void emit32(Buf* b, uint32_t v) { for (int i = 0; i < 4; i++) emit(b, (uint8_t)(v >> (8 * i))); }
static void emit64(Buf* b, uint64_t v) { for (int i = 0; i < 8; i++) emit(b, (uint8_t)(v >> (8 * i))); }

static size_t fail(char* err, size_t cap, const char* msg) {
    if (err && cap) { size_t n = strlen(msg); if (n >= cap) n = cap - 1; memcpy(err, msg, n); err[n] = 0; }
    return 0;
}

/* ── operands ────────────────────────────────────────────────────────────── */
enum { O_NONE = 0, O_REG, O_MEM, O_IMM };

typedef struct {
    int  has_base, base;        /* GPR index 0..15 */
    int  has_index, index, scale;
    int64_t disp;
    int  size_hint;             /* 0 unspec, else 1/2/4/8/16 */
} Mem;

typedef struct {
    int kind;
    int reg_size;               /* 1/2/4/8 for GPR, 16 for xmm */
    int reg_idx;
    int reg_high8;              /* ah/ch/dh/bh */
    Mem mem;
    int64_t imm;
    int imm_isfloat;            /* value already baked into imm_f32 */
    uint32_t imm_f32;
} Operand;

/* register table */
typedef struct { const char* name; uint8_t size; uint8_t idx; uint8_t high8; } RegDef;
static const RegDef kRegs[] = {
    {"rax",8,0,0},{"rcx",8,1,0},{"rdx",8,2,0},{"rbx",8,3,0},{"rsp",8,4,0},{"rbp",8,5,0},{"rsi",8,6,0},{"rdi",8,7,0},
    {"r8",8,8,0},{"r9",8,9,0},{"r10",8,10,0},{"r11",8,11,0},{"r12",8,12,0},{"r13",8,13,0},{"r14",8,14,0},{"r15",8,15,0},
    {"eax",4,0,0},{"ecx",4,1,0},{"edx",4,2,0},{"ebx",4,3,0},{"esp",4,4,0},{"ebp",4,5,0},{"esi",4,6,0},{"edi",4,7,0},
    {"r8d",4,8,0},{"r9d",4,9,0},{"r10d",4,10,0},{"r11d",4,11,0},{"r12d",4,12,0},{"r13d",4,13,0},{"r14d",4,14,0},{"r15d",4,15,0},
    {"ax",2,0,0},{"cx",2,1,0},{"dx",2,2,0},{"bx",2,3,0},{"sp",2,4,0},{"bp",2,5,0},{"si",2,6,0},{"di",2,7,0},
    {"r8w",2,8,0},{"r9w",2,9,0},{"r10w",2,10,0},{"r11w",2,11,0},{"r12w",2,12,0},{"r13w",2,13,0},{"r14w",2,14,0},{"r15w",2,15,0},
    {"al",1,0,0},{"cl",1,1,0},{"dl",1,2,0},{"bl",1,3,0},{"spl",1,4,0},{"bpl",1,5,0},{"sil",1,6,0},{"dil",1,7,0},
    {"r8b",1,8,0},{"r9b",1,9,0},{"r10b",1,10,0},{"r11b",1,11,0},{"r12b",1,12,0},{"r13b",1,13,0},{"r14b",1,14,0},{"r15b",1,15,0},
    {"ah",1,4,1},{"ch",1,5,1},{"dh",1,6,1},{"bh",1,7,1},
    {"xmm0",16,0,0},{"xmm1",16,1,0},{"xmm2",16,2,0},{"xmm3",16,3,0},{"xmm4",16,4,0},{"xmm5",16,5,0},{"xmm6",16,6,0},{"xmm7",16,7,0},
    {"xmm8",16,8,0},{"xmm9",16,9,0},{"xmm10",16,10,0},{"xmm11",16,11,0},{"xmm12",16,12,0},{"xmm13",16,13,0},{"xmm14",16,14,0},{"xmm15",16,15,0},
};

static int reg_lookup(const char* s, Operand* o) {
    for (size_t i = 0; i < sizeof(kRegs) / sizeof(kRegs[0]); i++) {
        if (strcmp(s, kRegs[i].name) == 0) {
            o->kind = O_REG; o->reg_size = kRegs[i].size; o->reg_idx = kRegs[i].idx; o->reg_high8 = kRegs[i].high8;
            return 1;
        }
    }
    return 0;
}

/* trim ascii spaces/tabs in place */
static char* trim(char* s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}

/* parse a signed integer; default_hex selects the base when no 0x/h marker. */
static int parse_num(const char* s, int default_hex, int64_t* out) {
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if (!*s) return 0;
    int base = default_hex ? 16 : 10;
    size_t len = strlen(s);
    if (len > 1 && (s[len - 1] == 'h' || s[len - 1] == 'H')) { base = 16; len--; }
    size_t start = 0;
    if (len >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; start = 2; }
    if (start == len) return 0;
    uint64_t v = 0;
    for (size_t i = start; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        int d = c >= '0' && c <= '9' ? c - '0'
              : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || d >= base || v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return 0;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    if (neg && v > (uint64_t)INT64_MAX + 1) return 0;
    uint64_t bits = neg ? 0ull - v : v;
    memcpy(out, &bits, sizeof(bits));
    return 1;
}

/* parse an immediate operand, including (float)N / (double)N (double→64-bit). */
static int parse_imm(const char* s, Operand* o) {
    o->kind = O_IMM; o->imm_isfloat = 0;
    if (_strnicmp(s, "(float)", 7) == 0) {
        float f = (float)atof(s + 7);
        uint32_t bits; memcpy(&bits, &f, 4);
        o->imm = (int64_t)(int32_t)bits; o->imm_isfloat = 1; o->imm_f32 = bits; return 1;
    }
    if (_strnicmp(s, "(double)", 8) == 0) {
        double d = atof(s + 8);
        uint64_t bits; memcpy(&bits, &d, 8);
        o->imm = (int64_t)bits; return 1;
    }
    return parse_num(s, 0, &o->imm);
}

static int size_from_keyword(const char* s, int* consumed) {
    struct { const char* k; int sz; } tab[] = {
        {"xmmword", 16}, {"qword", 8}, {"dword", 4}, {"word", 2}, {"byte", 1},
    };
    for (int i = 0; i < 5; i++) {
        size_t kl = strlen(tab[i].k);
        if (_strnicmp(s, tab[i].k, kl) == 0 && (s[kl] == 0 || s[kl] == ' ' || s[kl] == '\t' || s[kl] == '[')) {
            const char* r = s + kl;
            while (*r == ' ' || *r == '\t') r++;
            if (_strnicmp(r, "ptr", 3) == 0) { r += 3; while (*r == ' ' || *r == '\t') r++; }
            *consumed = (int)(r - s);
            return tab[i].sz;
        }
    }
    *consumed = 0;
    return 0;
}

/* parse a memory operand "[base + index*scale + disp]" with optional size kw. */
static int parse_mem(const char* s, Operand* o, char* err, size_t ec) {
    o->kind = O_MEM;
    memset(&o->mem, 0, sizeof(o->mem));
    o->mem.scale = 1;
    int consumed = 0;
    o->mem.size_hint = size_from_keyword(s, &consumed);
    s += consumed;
    while (*s == ' ' || *s == '\t') s++;
    if (*s != '[') return fail(err, ec, "expected '[' in memory operand");
    s++;
    char body[160]; size_t bn = 0;
    while (*s && *s != ']' && bn < sizeof(body) - 1) body[bn++] = *s++;
    body[bn] = 0;
    if (*s != ']') return fail(err, ec, "missing ']' in memory operand");
    if (*trim((char*)s + 1)) return fail(err, ec, "unexpected text after memory operand");

    /* split into +/- terms */
    int sign = 1, need_term = 1, unary = 0, had_term = 0; size_t i = 0;
    while (body[i]) {
        while (body[i] == ' ' || body[i] == '\t') i++;
        if (body[i] == '+' || body[i] == '-') {
            int next = body[i] == '-' ? -1 : 1;
            if (need_term) {
                if (unary) return fail(err, ec, "empty memory term");
                sign *= next;
                unary = 1;
            } else {
                sign = next;
                need_term = 1;
                unary = 0;
            }
            i++; continue;
        }
        if (!body[i]) break;
        char term[80]; size_t tn = 0;
        while (body[i] && body[i] != '+' && body[i] != '-' && tn < sizeof(term) - 1) term[tn++] = body[i++];
        if (body[i] && body[i] != '+' && body[i] != '-') return fail(err, ec, "memory term too long");
        term[tn] = 0;
        char* t = trim(term);
        if (!*t) continue;
        need_term = 0;
        had_term = 1;
        char* star = strchr(t, '*');
        if (star) {
            if (sign < 0) return fail(err, ec, "cannot subtract an index register");
            *star = 0; char* a = trim(t); char* bb = trim(star + 1);
            Operand rtmp; int64_t sc;
            char* regtok = a; char* sctok = bb;
            Operand rchk;
            if (!reg_lookup(a, &rchk)) { regtok = bb; sctok = a; }
            if (!reg_lookup(regtok, &rtmp) || rtmp.reg_size != 8)
                return fail(err, ec, "scaled index must be a 64-bit register");
            if (!parse_num(sctok, 0, &sc) || (sc != 1 && sc != 2 && sc != 4 && sc != 8))
                return fail(err, ec, "scale must be 1, 2, 4 or 8");
            o->mem.has_index = 1; o->mem.index = rtmp.reg_idx; o->mem.scale = (int)sc;
            continue;
        }
        Operand rtmp;
        if (reg_lookup(t, &rtmp)) {
            if (sign < 0) return fail(err, ec, "cannot subtract a base/index register");
            if (rtmp.reg_size != 8) return fail(err, ec, "memory base/index must be a 64-bit register");
            if (!o->mem.has_base) { o->mem.has_base = 1; o->mem.base = rtmp.reg_idx; }
            else if (!o->mem.has_index) { o->mem.has_index = 1; o->mem.index = rtmp.reg_idx; o->mem.scale = 1; }
            else return fail(err, ec, "too many registers in memory operand");
        } else {
            int64_t d;
            if (!parse_num(t, 1 /*hex default for addresses*/, &d)) return fail(err, ec, "bad term in memory operand");
            if (sign < 0) {
                if (d == INT64_MIN) return fail(err, ec, "displacement overflow");
                d = -d;
            }
            if ((d > 0 && o->mem.disp > INT64_MAX - d) ||
                (d < 0 && o->mem.disp < INT64_MIN - d)) return fail(err, ec, "displacement overflow");
            o->mem.disp += d;
        }
    }
    if (!had_term || need_term) return fail(err, ec, "empty memory term");
    if (o->mem.has_index && o->mem.index == 4) return fail(err, ec, "rsp cannot be an index register");
    return 1;
}

static int parse_operand(const char* raw, Operand* o, char* err, size_t ec) {
    char buf[200];
    if (strlen(raw) >= sizeof(buf)) return fail(err, ec, "operand too long");
    strcpy_s(buf, sizeof(buf), raw);
    char* s = trim(buf);
    memset(o, 0, sizeof(*o));
    if (!*s) { o->kind = O_NONE; return 1; }
    /* memory? (has a '[' possibly preceded by a size keyword) */
    if (strchr(s, '[')) return parse_mem(s, o, err, ec);
    if (reg_lookup(s, o)) return 1;
    if (parse_imm(s, o)) return 1;
    return fail(err, ec, "unrecognized operand");
}

/* ── emit helpers ────────────────────────────────────────────────────────── */
static int scale_bits(int s) { return s == 8 ? 3 : s == 4 ? 2 : s == 2 ? 1 : 0; }

/* emit ModRM/SIB/disp for a memory r/m with a given reg field (low 3 bits). */
static int emit_mem_tail(Buf* b, int regfield, const Mem* m, char* err, size_t ec) {
    int rf = regfield & 7;
    if (!m->has_base && !m->has_index) {
        if (m->disp < INT32_MIN || m->disp > INT32_MAX)
            return fail(err, ec, "absolute address too large; load it into a register first");
        emit(b, (uint8_t)(0x00 | (rf << 3) | 0x04));
        emit(b, (uint8_t)(0x00 | (0x04 << 3) | 0x05));
        emit32(b, (uint32_t)(int32_t)m->disp);
        return 1;
    }
    if (!m->has_base && m->has_index) {
        if (m->disp < INT32_MIN || m->disp > INT32_MAX)
            return fail(err, ec, "displacement out of range");
        emit(b, (uint8_t)(0x00 | (rf << 3) | 0x04));
        emit(b, (uint8_t)((scale_bits(m->scale) << 6) | ((m->index & 7) << 3) | 0x05));
        emit32(b, (uint32_t)(int32_t)m->disp);
        return 1;
    }
    int basel = m->base & 7;
    int use_sib = m->has_index || basel == 4;
    int mod, dispb;
    if (m->disp == 0 && basel != 5) { mod = 0; dispb = 0; }
    else if (m->disp >= -128 && m->disp <= 127) { mod = 1; dispb = 1; }
    else if (m->disp >= INT32_MIN && m->disp <= INT32_MAX) { mod = 2; dispb = 4; }
    else return fail(err, ec, "displacement out of range");
    if (use_sib) {
        emit(b, (uint8_t)((mod << 6) | (rf << 3) | 0x04));
        int idx = m->has_index ? (m->index & 7) : 4;
        emit(b, (uint8_t)((scale_bits(m->scale) << 6) | (idx << 3) | basel));
    } else {
        emit(b, (uint8_t)((mod << 6) | (rf << 3) | basel));
    }
    if (dispb == 1) emit(b, (uint8_t)(int8_t)m->disp);
    else if (dispb == 4) emit32(b, (uint32_t)(int32_t)m->disp);
    return 1;
}

/* full r/m encode: prefixes, REX, opcode(s), ModRM, SIB, disp. */
static int emit_rm(Buf* b, const uint8_t* pre, int npre, int rexW,
                   const uint8_t* opc, int nopc, int regfield,
                   const Operand* rm, int force_rex, int forbid_rex,
                   char* err, size_t ec) {
    if (rm->kind != O_REG && rm->kind != O_MEM)
        return fail(err, ec, "expected a register or memory operand");
    int R = (regfield >= 8) ? 1 : 0, X = 0, B = 0;
    if (rm->kind == O_REG) {
        B = (rm->reg_idx >= 8) ? 1 : 0;
        if (rm->reg_high8) forbid_rex = 1;
        if (rm->reg_size == 1 && rm->reg_idx >= 4 && !rm->reg_high8) force_rex = 1;
    } else {
        if (rm->mem.has_base) B = (rm->mem.base >= 8) ? 1 : 0;
        if (rm->mem.has_index) X = (rm->mem.index >= 8) ? 1 : 0;
    }
    int needrex = rexW || R || X || B || force_rex;
    if (needrex && forbid_rex) return fail(err, ec, "cannot combine ah/bh/ch/dh with a REX-required operand");
    for (int i = 0; i < npre; i++) emit(b, pre[i]);
    if (needrex) emit(b, (uint8_t)(0x40 | (rexW << 3) | (R << 2) | (X << 1) | B));
    for (int i = 0; i < nopc; i++) emit(b, opc[i]);
    if (rm->kind == O_REG) {
        emit(b, (uint8_t)(0xC0 | ((regfield & 7) << 3) | (rm->reg_idx & 7)));
        return 1;
    }
    return emit_mem_tail(b, regfield, &rm->mem, err, ec);
}

/* ── mnemonic helpers ────────────────────────────────────────────────────── */
static int streqi(const char* a, const char* b) { return _stricmp(a, b) == 0; }

static int relative32(uint64_t at, uint64_t target, size_t len, int32_t* rel) {
    if (at > UINT64_MAX - len) return 0;
    uint64_t next = at + len;
    if (target >= next) {
        uint64_t delta = target - next;
        if (delta > INT32_MAX) return 0;
        *rel = (int32_t)delta;
    } else {
        uint64_t delta = next - target;
        if (delta > (uint64_t)INT32_MAX + 1) return 0;
        *rel = (int32_t)(-(int64_t)delta);
    }
    return 1;
}

/* operation operand size for a two-GPR-ish op given a register operand. */
static int gpr_prefixes(int size, uint8_t* pre, int* npre, int* rexW, char* err, size_t ec) {
    *npre = 0; *rexW = 0;
    if (size == 2) { pre[(*npre)++] = 0x66; }
    else if (size == 8) { *rexW = 1; }
    else if (size != 1 && size != 4) return fail(err, ec, "bad operand size");
    return 1;
}

/* ── public: encode one instruction ─────────────────────────────────────── */
size_t umf_asm_encode(const char* line, uint64_t rip, uint8_t* out, size_t cap, char* err, size_t ec) {
    if (err && ec) err[0] = 0;
    char work[512];
    if (!line) line = "";
    size_t len = 0;
    while (line[len] && line[len] != ';' && !(line[len] == '/' && line[len + 1] == '/')) len++;
    if (len >= sizeof(work)) return fail(err, ec, "instruction line too long");
    memcpy(work, line, len);
    work[len] = 0;
    char* s = trim(work);
    if (!*s) return 0;                 /* blank/comment: 0 bytes, empty err */

    /* split mnemonic | operand string */
    char mn[16]; size_t mi = 0;
    while (*s && *s != ' ' && *s && *s != '\t' && mi < sizeof(mn) - 1) mn[mi++] = (char)tolower((unsigned char)*s++);
    if (*s && *s != ' ' && *s != '\t') return fail(err, ec, "mnemonic too long");
    mn[mi] = 0;
    char* rest = trim(s);

    /* ── data directives (hex-by-default byte lists) ── */
    if (streqi(mn, "db") || streqi(mn, "dw") || streqi(mn, "dd") || streqi(mn, "dq")) {
        int unit = streqi(mn, "db") ? 1 : streqi(mn, "dw") ? 2 : streqi(mn, "dd") ? 4 : 8;
        Buf db = { out, cap, 0, 1 };
        char* c = rest;
        char tok[128];
        while (*c) {
            /* tokens may be separated by commas and/or whitespace: both
               "db 90, 90" and data/AOB style "db 29 41 40" are accepted. */
            while (*c == ',' || *c == ' ' || *c == '\t') c++;
            if (!*c) break;
            size_t tn = 0; int depth = 0;
            while (*c && (depth || (*c != ',' && *c != ' ' && *c != '\t'))) {
                if (*c == '(') depth++; else if (*c == ')' && depth) depth--;
                if (tn == sizeof(tok) - 1) return fail(err, ec, "data token too long");
                tok[tn++] = *c;
                c++;
            }
            tok[tn] = 0;
            char* t = trim(tok);
            if (*t) {
                int64_t v;
                if (_strnicmp(t, "(float)", 7) == 0) { float f = (float)atof(t + 7); uint32_t bits; memcpy(&bits, &f, 4); v = (int64_t)(uint32_t)bits; }
                else if (_strnicmp(t, "(double)", 8) == 0) { double d = atof(t + 8); uint64_t bits; memcpy(&bits, &d, 8); v = (int64_t)bits; }
                else if (!parse_num(t, 1, &v)) return fail(err, ec, "bad data value");
                if (unit == 1) emit(&db, (uint8_t)v);
                else if (unit == 2) emit16(&db, (uint16_t)v);
                else if (unit == 4) emit32(&db, (uint32_t)v);
                else emit64(&db, (uint64_t)v);
            }
        }
        return db.ok && db.n <= cap ? db.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* split operands at top-level commas (not inside [] or ()) */
    Operand ops[3]; int nop = 0;
    {
        int depth = 0; char tok[200]; size_t tn = 0;
        for (char* c = rest; ; c++) {
            if (*c == '[' || *c == '(') depth++;
            else if (*c == ']' || *c == ')') { if (depth) depth--; }
            if ((*c == ',' && depth == 0) || *c == 0) {
                tok[tn] = 0;
                char* tt = trim(tok);
                if (!*tt && (nop > 0 || *c == ',')) return fail(err, ec, "empty operand");
                if (*tt || nop > 0 || *c == ',') {
                    if (*tt) {
                        if (nop >= 3) return fail(err, ec, "too many operands");
                        if (!parse_operand(tt, &ops[nop], err, ec)) return 0;
                        nop++;
                    }
                }
                tn = 0;
                if (*c == 0) break;
            } else {
                if (tn == sizeof(tok) - 1) return fail(err, ec, "operand too long");
                tok[tn++] = *c;
            }
        }
    }

    Buf b = { out, cap, 0, 1 };
    uint8_t pre[4]; int npre = 0, rexW = 0;

    /* ── zero-operand ── */
    if (nop == 0) {
        if (streqi(mn, "nop")) emit(&b, 0x90);
        else if (streqi(mn, "ret") || streqi(mn, "retn")) emit(&b, 0xC3);
        else if (streqi(mn, "int3")) emit(&b, 0xCC);
        else if (streqi(mn, "leave")) emit(&b, 0xC9);
        else if (streqi(mn, "cdq")) emit(&b, 0x99);
        else if (streqi(mn, "cqo")) { emit(&b, 0x48); emit(&b, 0x99); }
        else if (streqi(mn, "pushfq") || streqi(mn, "pushf")) emit(&b, 0x9C);
        else if (streqi(mn, "popfq") || streqi(mn, "popf")) emit(&b, 0x9D);
        else if (streqi(mn, "stc")) emit(&b, 0xF9);
        else if (streqi(mn, "clc")) emit(&b, 0xF8);
        else if (streqi(mn, "hlt")) emit(&b, 0xF4);
        else if (streqi(mn, "ud2")) { emit(&b, 0x0F); emit(&b, 0x0B); }
        else return fail(err, ec, "unknown or non-zero-operand mnemonic");
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── push / pop ── */
    if (streqi(mn, "push") || streqi(mn, "pop")) {
        int is_push = streqi(mn, "push");
        if (ops[0].kind == O_REG) {
            if (ops[0].reg_size != 8) return fail(err, ec, "push/pop requires a 64-bit register");
            if (ops[0].reg_idx >= 8) emit(&b, 0x41);
            emit(&b, (uint8_t)((is_push ? 0x50 : 0x58) + (ops[0].reg_idx & 7)));
        } else if (is_push && ops[0].kind == O_IMM) {
            if (ops[0].imm >= -128 && ops[0].imm <= 127) { emit(&b, 0x6A); emit(&b, (uint8_t)(int8_t)ops[0].imm); }
            else { emit(&b, 0x68); emit32(&b, (uint32_t)(int32_t)ops[0].imm); }
        } else if (is_push && ops[0].kind == O_MEM) {
            uint8_t op = 0xFF; if (!emit_rm(&b, NULL, 0, 0, &op, 1, 6, &ops[0], 0, 0, err, ec)) return 0;
        } else return fail(err, ec, "bad push/pop operand");
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── branches ── */
    {
        int isjmp = streqi(mn, "jmp"), iscall = streqi(mn, "call");
        int cc = -1;
        static const struct { const char* n; int code; } J[] = {
            {"jo",0},{"jno",1},{"jb",2},{"jnae",2},{"jc",2},{"jae",3},{"jnb",3},{"jnc",3},
            {"je",4},{"jz",4},{"jne",5},{"jnz",5},{"jbe",6},{"jna",6},{"ja",7},{"jnbe",7},
            {"js",8},{"jns",9},{"jp",10},{"jpe",10},{"jnp",11},{"jpo",11},
            {"jl",12},{"jnge",12},{"jge",13},{"jnl",13},{"jle",14},{"jng",14},{"jg",15},{"jnle",15},
        };
        for (size_t i = 0; i < sizeof(J) / sizeof(J[0]); i++) if (streqi(mn, J[i].n)) { cc = J[i].code; break; }
        if (isjmp || iscall || cc >= 0) {
            if (nop != 1) return fail(err, ec, "branch requires one operand");
            if (ops[0].kind == O_IMM) {
                uint64_t target = (uint64_t)ops[0].imm;
                int32_t rel;
                if (!relative32(rip, target, cc >= 0 ? 6 : 5, &rel))
                    return fail(err, ec, "branch target is outside rel32 range; use a near cave or jmpabs");
                if (cc >= 0) {
                    emit(&b, 0x0F); emit(&b, (uint8_t)(0x80 + cc)); emit32(&b, (uint32_t)rel);
                } else {
                    emit(&b, isjmp ? 0xE9 : 0xE8); emit32(&b, (uint32_t)rel);
                }
            } else if ((isjmp || iscall) && (ops[0].kind == O_REG || ops[0].kind == O_MEM)) {
                if (ops[0].kind == O_REG && ops[0].reg_size != 8) return fail(err, ec, "indirect jmp/call needs a 64-bit register");
                uint8_t op = 0xFF; if (!emit_rm(&b, NULL, 0, 0, &op, 1, isjmp ? 4 : 2, &ops[0], 0, 0, err, ec)) return 0;
            } else return fail(err, ec, "bad branch operand");
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
    }

    /* ── lea ── */
    if (streqi(mn, "lea")) {
        if (nop != 2 || ops[0].kind != O_REG || ops[1].kind != O_MEM) return fail(err, ec, "lea reg, [mem]");
        if (!gpr_prefixes(ops[0].reg_size, pre, &npre, &rexW, err, ec)) return 0;
        uint8_t op = 0x8D;
        if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── inc / dec / neg / not ── */
    if (streqi(mn, "inc") || streqi(mn, "dec") || streqi(mn, "neg") || streqi(mn, "not")) {
        /* inc/dec live in the FE/FF group (/0,/1); neg/not in F6/F7 (/3,/2). */
        int grp_incdec = streqi(mn, "inc") || streqi(mn, "dec");
        int ext = streqi(mn, "inc") ? 0 : streqi(mn, "dec") ? 1 : streqi(mn, "not") ? 2 : 3;
        int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
        if (!size) return fail(err, ec, "size required (e.g. dword ptr [..])");
        if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
        uint8_t op = grp_incdec ? (size == 1 ? 0xFE : 0xFF) : (size == 1 ? 0xF6 : 0xF7);
        int fr = (size == 1 && ops[0].kind == O_REG && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
        if (!emit_rm(&b, pre, npre, rexW, &op, 1, ext, &ops[0], fr, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── movzx / movsx / movsxd ── */
    if (streqi(mn, "movzx") || streqi(mn, "movsx") || streqi(mn, "movsxd")) {
        if (nop != 2 || ops[0].kind != O_REG) return fail(err, ec, "movzx/movsx reg, r/m");
        int dst = ops[0].reg_size;
        int src = ops[1].kind == O_REG ? ops[1].reg_size : ops[1].mem.size_hint;
        if (streqi(mn, "movsxd")) {
            if (dst != 8 || src != 4) return fail(err, ec, "movsxd r64, r/m32");
            if (!gpr_prefixes(8, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = 0x63; if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        } else {
            if (!src) return fail(err, ec, "source size required (byte/word ptr)");
            if (src != 1 && src != 2) return fail(err, ec, "movzx/movsx source must be byte or word");
            if (!gpr_prefixes(dst, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op[2] = { 0x0F, 0 };
            int zx = streqi(mn, "movzx");
            op[1] = (uint8_t)((zx ? 0xB6 : 0xBE) + (src == 2 ? 1 : 0));
            if (!emit_rm(&b, pre, npre, rexW, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        }
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── shifts / rotates: r/m by imm8 or by CL ── */
    {
        struct ShiftDef { const char* n; int ext; };
        static const struct ShiftDef SH[] = {
            {"rol",0},{"ror",1},{"rcl",2},{"rcr",3},{"shl",4},{"sal",4},{"shr",5},{"sar",7},
        };
        for (size_t i = 0; i < sizeof(SH) / sizeof(SH[0]); i++) {
            if (!streqi(mn, SH[i].n)) continue;
            if (nop != 2) return fail(err, ec, "shift needs two operands (r/m, imm8 or cl)");
            int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
            if (!size) return fail(err, ec, "size required (e.g. dword ptr [..])");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            int fr = (size == 1 && ops[0].kind == O_REG && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
            if (ops[1].kind == O_REG) {                 /* ..., cl */
                if (ops[1].reg_size != 1 || ops[1].reg_idx != 1 || ops[1].reg_high8)
                    return fail(err, ec, "a variable shift count must be cl");
                uint8_t op = (size == 1) ? 0xD2 : 0xD3;
                if (!emit_rm(&b, pre, npre, rexW, &op, 1, SH[i].ext, &ops[0], fr, 0, err, ec)) return 0;
            } else if (ops[1].kind == O_IMM) {
                if (ops[1].imm == 1) {                  /* shorter by-1 form */
                    uint8_t op = (size == 1) ? 0xD0 : 0xD1;
                    if (!emit_rm(&b, pre, npre, rexW, &op, 1, SH[i].ext, &ops[0], fr, 0, err, ec)) return 0;
                } else {
                    uint8_t op = (size == 1) ? 0xC0 : 0xC1;
                    if (!emit_rm(&b, pre, npre, rexW, &op, 1, SH[i].ext, &ops[0], fr, 0, err, ec)) return 0;
                    emit(&b, (uint8_t)(ops[1].imm & 0x3F));
                }
            } else {
                return fail(err, ec, "shift count must be an immediate or cl");
            }
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
    }

    /* ── imul (1, 2 and 3 operand forms) ── */
    if (streqi(mn, "imul")) {
        if (nop == 1) {
            int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
            if (!size) return fail(err, ec, "size required (e.g. dword ptr [..])");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0xF6 : 0xF7;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, 5, &ops[0], 0, 0, err, ec)) return 0;
        } else if (nop == 2 || nop == 3) {
            if (ops[0].kind != O_REG) return fail(err, ec, "imul destination must be a register");
            int size = ops[0].reg_size;
            if (size == 1 || size == 16) return fail(err, ec, "imul needs a 16/32/64-bit register");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            if (nop == 2) {
                uint8_t op[2] = { 0x0F, 0xAF };
                if (!emit_rm(&b, pre, npre, rexW, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
            } else {
                if (ops[2].kind != O_IMM) return fail(err, ec, "imul reg, r/m, imm");
                int64_t v = ops[2].imm;
                if (v >= -128 && v <= 127) {
                    uint8_t op = 0x6B;
                    if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
                    emit(&b, (uint8_t)(int8_t)v);
                } else {
                    uint8_t op = 0x69;
                    if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
                    if (size == 2) emit16(&b, (uint16_t)v); else emit32(&b, (uint32_t)(int32_t)v);
                }
            }
        } else {
            return fail(err, ec, "imul takes 1, 2 or 3 operands");
        }
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── mul / div / idiv (one operand, implicit rax) ── */
    if (streqi(mn, "mul") || streqi(mn, "div") || streqi(mn, "idiv")) {
        int ext = streqi(mn, "mul") ? 4 : streqi(mn, "div") ? 6 : 7;
        if (nop != 1) return fail(err, ec, "mul/div/idiv take one operand");
        int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
        if (!size) return fail(err, ec, "size required (e.g. dword ptr [..])");
        if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
        uint8_t op = (size == 1) ? 0xF6 : 0xF7;
        if (!emit_rm(&b, pre, npre, rexW, &op, 1, ext, &ops[0], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── cmovcc ── */
    {
        struct CmovDef { const char* n; int code; };
        static const struct CmovDef CM[] = {
            {"cmovo",0},{"cmovno",1},{"cmovb",2},{"cmovc",2},{"cmovae",3},{"cmovnb",3},
            {"cmove",4},{"cmovz",4},{"cmovne",5},{"cmovnz",5},{"cmovbe",6},{"cmova",7},
            {"cmovs",8},{"cmovns",9},{"cmovp",10},{"cmovnp",11},
            {"cmovl",12},{"cmovge",13},{"cmovle",14},{"cmovg",15},
        };
        for (size_t i = 0; i < sizeof(CM) / sizeof(CM[0]); i++) {
            if (!streqi(mn, CM[i].n)) continue;
            if (nop != 2 || ops[0].kind != O_REG) return fail(err, ec, "cmovcc reg, r/m");
            int size = ops[0].reg_size;
            if (size == 1 || size == 16) return fail(err, ec, "cmovcc needs a 16/32/64-bit register");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op[2] = { 0x0F, (uint8_t)(0x40 + CM[i].code) };
            if (!emit_rm(&b, pre, npre, rexW, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
    }

    /* ── setcc r/m8 ── */
    if (mn[0] && (mn[0] == 's' || mn[0] == 'S') && (mn[1] == 'e' || mn[1] == 'E') &&
        (mn[2] == 't' || mn[2] == 'T') && mn[3]) {
        /* Same condition suffixes as cmovcc; the opcode is 0F 90+cc /0. */
        static const struct { const char* n; int code; } SS[] = {
            {"o",0},{"no",1},{"b",2},{"c",2},{"nae",2},{"ae",3},{"nb",3},{"nc",3},
            {"e",4},{"z",4},{"ne",5},{"nz",5},{"be",6},{"na",6},{"a",7},{"nbe",7},
            {"s",8},{"ns",9},{"p",10},{"pe",10},{"np",11},{"po",11},
            {"l",12},{"nge",12},{"ge",13},{"nl",13},{"le",14},{"ng",14},{"g",15},{"nle",15},
        };
        int cc = -1;
        for (size_t i = 0; i < sizeof(SS) / sizeof(SS[0]); i++)
            if (streqi(mn + 3, SS[i].n)) { cc = SS[i].code; break; }
        if (cc >= 0) {
            if (nop != 1) return fail(err, ec, "setcc takes one 8-bit operand");
            size_t sz = ops[0].kind == O_REG ? (size_t)ops[0].reg_size : ops[0].mem.size_hint;
            if (sz != 1) return fail(err, ec, "setcc needs an 8-bit register or byte ptr [..]");
            /* No REX.W; a low-byte register 4-7 needs a REX prefix (not a high-byte
             * register), which emit_rm handles via the force flag. */
            int fr = (ops[0].kind == O_REG && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
            uint8_t op[2] = { 0x0F, (uint8_t)(0x90 + cc) };
            if (!emit_rm(&b, NULL, 0, 0, op, 2, 0, &ops[0], fr, 0, err, ec)) return 0;
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
    }

    /* ── bsf / bsr reg, r/m ── */
    if (streqi(mn, "bsf") || streqi(mn, "bsr")) {
        if (nop != 2 || ops[0].kind != O_REG) return fail(err, ec, "bsf/bsr reg, r/m");
        int size = ops[0].reg_size;
        int ssize = ops[1].kind == O_REG ? ops[1].reg_size : ops[1].mem.size_hint;
        if (size != 2 && size != 4 && size != 8) return fail(err, ec, "bsf/bsr needs a 16/32/64-bit register");
        if (ssize && ssize != size) return fail(err, ec, "bsf/bsr operands must be the same size");
        if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
        uint8_t op[2] = { 0x0F, (uint8_t)(streqi(mn, "bsf") ? 0xBC : 0xBD) };
        if (!emit_rm(&b, pre, npre, rexW, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── bt / bts / btr / btc: r/m, reg (0F A3/AB/B3/BB) or r/m, imm8 (0F BA /4-/7) ── */
    if (streqi(mn, "bt") || streqi(mn, "bts") || streqi(mn, "btr") || streqi(mn, "btc")) {
        if (nop != 2) return fail(err, ec, "bt/bts/btr/btc r/m, reg or r/m, imm8");
        int opc = streqi(mn, "bt") ? 0xA3 : streqi(mn, "bts") ? 0xAB : streqi(mn, "btr") ? 0xB3 : 0xBB;
        int ext = streqi(mn, "bt") ? 4 : streqi(mn, "bts") ? 5 : streqi(mn, "btr") ? 6 : 7;
        if (ops[1].kind == O_IMM) {
            int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
            if (size != 2 && size != 4 && size != 8) return fail(err, ec, "bt group needs a 16/32/64-bit operand");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op[2] = { 0x0F, 0xBA };
            if (!emit_rm(&b, pre, npre, rexW, op, 2, ext, &ops[0], 0, 0, err, ec)) return 0;
            emit(&b, (uint8_t)(ops[1].imm & 0xFF));
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
        if (ops[1].kind != O_REG) return fail(err, ec, "bt group bit index must be a register or imm8");
        int size = ops[1].reg_size;
        int msize = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
        if (size != 2 && size != 4 && size != 8) return fail(err, ec, "bt group needs a 16/32/64-bit register");
        if (msize && msize != size) return fail(err, ec, "bt group operands must be the same size");
        if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
        uint8_t op[2] = { 0x0F, (uint8_t)opc };
        if (!emit_rm(&b, pre, npre, rexW, op, 2, ops[1].reg_idx, &ops[0], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── xchg r/m, reg (and reg, r/m) ── */
    if (streqi(mn, "xchg")) {
        if (nop != 2) return fail(err, ec, "xchg needs two operands");
        /* One side must be a register; pick it as the ModRM.reg field. */
        int ri = -1, mi = -1;
        if (ops[0].kind == O_REG && ops[1].kind == O_MEM) { ri = 0; mi = 1; }
        else if (ops[1].kind == O_REG && ops[0].kind == O_MEM) { ri = 1; mi = 0; }
        else if (ops[0].kind == O_REG && ops[1].kind == O_REG) { ri = 1; mi = 0; }
        else return fail(err, ec, "xchg needs at least one register");
        int size = ops[ri].reg_size;
        int msize = ops[mi].kind == O_REG ? ops[mi].reg_size : ops[mi].mem.size_hint;
        if (size != 1 && size != 2 && size != 4 && size != 8) return fail(err, ec, "bad xchg size");
        if (msize && msize != size) return fail(err, ec, "xchg operands must be the same size");
        if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
        int fr = (size == 1 && ops[mi].kind == O_REG && ops[mi].reg_idx >= 4 && !ops[mi].reg_high8) ? 1 : 0;
        uint8_t op = (size == 1) ? 0x86 : 0x87;
        if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[ri].reg_idx, &ops[mi], fr, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── jmpabs: 14-byte absolute jump, for a cave further than 2GB away ──
     * FF /4 with a RIP-relative displacement of 0 reads the 64-bit target that
     * follows the instruction, so it needs no register and no rel32 range. */
    if (streqi(mn, "jmpabs")) {
        if (nop != 1 || ops[0].kind != O_IMM) return fail(err, ec, "jmpabs <absolute address>");
        emit(&b, 0xFF);
        emit(&b, 0x25);
        emit32(&b, 0);
        emit64(&b, (uint64_t)ops[0].imm);
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── sse scalar / packed moves + arithmetic ── */
    {
        struct SseDef { const char* n; uint8_t pfx; uint8_t op; int store_ok; uint8_t store_op; };
        static const struct SseDef S[] = {
            {"movss",0xF3,0x10,1,0x11},{"movsd",0xF2,0x10,1,0x11},
            {"movups",0x00,0x10,1,0x11},{"movaps",0x00,0x28,1,0x29},
            {"addss",0xF3,0x58,0,0},{"subss",0xF3,0x5C,0,0},{"mulss",0xF3,0x59,0,0},{"divss",0xF3,0x5E,0,0},
            {"addsd",0xF2,0x58,0,0},{"subsd",0xF2,0x5C,0,0},{"mulsd",0xF2,0x59,0,0},{"divsd",0xF2,0x5E,0,0},
            {"comiss",0x00,0x2F,0,0},{"ucomiss",0x00,0x2E,0,0},{"comisd",0x66,0x2F,0,0},{"ucomisd",0x66,0x2E,0,0},
        };
        for (size_t i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
            if (!streqi(mn, S[i].n)) continue;
            if (nop != 2) return fail(err, ec, "sse op needs two operands");
            npre = 0;
            if (S[i].pfx) pre[npre++] = S[i].pfx;
            uint8_t op[2]; op[0] = 0x0F;
            if (ops[0].kind == O_REG && ops[0].reg_size == 16 &&
                (ops[1].kind == O_MEM || (ops[1].kind == O_REG && ops[1].reg_size == 16))) {
                op[1] = S[i].op;                 /* load: xmm <- xmm/mem */
                if (!emit_rm(&b, pre, npre, 0, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
            } else if (S[i].store_ok && ops[0].kind == O_MEM && ops[1].kind == O_REG && ops[1].reg_size == 16) {
                op[1] = S[i].store_op;           /* store: mem <- xmm */
                if (!emit_rm(&b, pre, npre, 0, op, 2, ops[1].reg_idx, &ops[0], 0, 0, err, ec)) return 0;
            } else return fail(err, ec, "bad sse operands");
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
    }

    /* ── test ── */
    if (streqi(mn, "test")) {
        if (nop != 2) return fail(err, ec, "test needs two operands");
        if (ops[1].kind == O_REG) {
            int size = ops[1].reg_size;
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0x84 : 0x85;
            int force = size == 1 && ops[1].reg_idx >= 4 && !ops[1].reg_high8;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[1].reg_idx, &ops[0], force, ops[1].reg_high8, err, ec)) return 0;
        } else if (ops[1].kind == O_IMM) {
            int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
            if (!size) return fail(err, ec, "size required for test r/m, imm");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0xF6 : 0xF7;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, 0, &ops[0], 0, 0, err, ec)) return 0;
            if (size == 1) emit(&b, (uint8_t)ops[1].imm);
            else if (size == 2) emit16(&b, (uint16_t)ops[1].imm);
            else emit32(&b, (uint32_t)(int32_t)ops[1].imm);
        } else return fail(err, ec, "bad test operands");
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── mov ── */
    if (streqi(mn, "mov")) {
        if (nop != 2) return fail(err, ec, "mov needs two operands");
        /* reg <- imm */
        if (ops[0].kind == O_REG && ops[1].kind == O_IMM) {
            int size = ops[0].reg_size; int idx = ops[0].reg_idx; int64_t v = ops[1].imm;
            if (size > 8) return fail(err, ec, "mov immediate requires a general-purpose register");
            if (size == 1) {
                int fr = (idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
                if (idx >= 8) emit(&b, (uint8_t)(0x40 | (idx >= 8))); else if (fr) emit(&b, 0x40);
                emit(&b, (uint8_t)(0xB0 + (idx & 7))); emit(&b, (uint8_t)v);
            } else if (size == 2) {
                emit(&b, 0x66); if (idx >= 8) emit(&b, 0x41); emit(&b, (uint8_t)(0xB8 + (idx & 7))); emit16(&b, (uint16_t)v);
            } else if (size == 4) {
                if (idx >= 8) emit(&b, 0x41); emit(&b, (uint8_t)(0xB8 + (idx & 7))); emit32(&b, (uint32_t)v);
            } else { /* 64 */
                if (v >= INT32_MIN && v <= INT32_MAX) {       /* C7 /0 id, sign-extended */
                    uint8_t op = 0xC7; if (!emit_rm(&b, NULL, 0, 1, &op, 1, 0, &ops[0], 0, 0, err, ec)) return 0;
                    emit32(&b, (uint32_t)(int32_t)v);
                } else {                                       /* movabs REX.W B8+r io */
                    emit(&b, (uint8_t)(0x48 | (idx >= 8 ? 1 : 0))); emit(&b, (uint8_t)(0xB8 + (idx & 7))); emit64(&b, (uint64_t)v);
                }
            }
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
        /* mem <- imm */
        if (ops[0].kind == O_MEM && ops[1].kind == O_IMM) {
            int size = ops[0].mem.size_hint ? ops[0].mem.size_hint : 4;
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0xC6 : 0xC7;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, 0, &ops[0], 0, 0, err, ec)) return 0;
            int64_t v = ops[1].imm;
            if (size == 1) emit(&b, (uint8_t)v);
            else if (size == 2) emit16(&b, (uint16_t)v);
            else emit32(&b, (uint32_t)(int32_t)v);         /* dword & qword use imm32 */
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
        /* reg <- reg/mem  and  mem <- reg */
        if (ops[0].kind == O_REG && (ops[1].kind == O_REG || ops[1].kind == O_MEM)) {
            int size = ops[0].reg_size;
            if (ops[1].kind == O_REG && ops[1].reg_size != size) return fail(err, ec, "mov register size mismatch");
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0x8A : 0x8B;        /* load: reg <- r/m */
            int fr = (size == 1 && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
            if (ops[1].kind == O_REG && size == 1 && ops[1].reg_idx >= 4 && !ops[1].reg_high8) fr = 1;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], fr, ops[0].reg_high8, err, ec)) return 0;
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
        if (ops[0].kind == O_MEM && ops[1].kind == O_REG) {
            int size = ops[1].reg_size;
            if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
            uint8_t op = (size == 1) ? 0x88 : 0x89;        /* store: r/m <- reg */
            int fr = (size == 1 && ops[1].reg_idx >= 4 && !ops[1].reg_high8) ? 1 : 0;
            if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[1].reg_idx, &ops[0], fr, ops[1].reg_high8, err, ec)) return 0;
            return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
        }
        return fail(err, ec, "unsupported mov form");
    }

    /* ── alu: add sub and or xor cmp ── */
    {
        struct AluDef { const char* n; uint8_t store; uint8_t load; uint8_t ext; };
        static const struct AluDef A[] = {
            {"add",0x00,0x02,0},{"or",0x08,0x0A,1},{"adc",0x10,0x12,2},{"and",0x20,0x22,4},
            {"sub",0x28,0x2A,5},{"sbb",0x18,0x1A,3},{"xor",0x30,0x32,6},{"cmp",0x38,0x3A,7},
        };
        for (size_t i = 0; i < sizeof(A) / sizeof(A[0]); i++) {
            if (!streqi(mn, A[i].n)) continue;
            if (nop != 2) return fail(err, ec, "alu op needs two operands");
            /* r/m, imm */
            if (ops[1].kind == O_IMM) {
                int size = ops[0].kind == O_REG ? ops[0].reg_size : ops[0].mem.size_hint;
                if (!size) return fail(err, ec, "size required for alu r/m, imm");
                if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
                int fr = (size == 1 && ops[0].kind == O_REG && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
                int64_t v = ops[1].imm;
                if (size == 1) {
                    uint8_t op = 0x80; if (!emit_rm(&b, pre, npre, rexW, &op, 1, A[i].ext, &ops[0], fr, 0, err, ec)) return 0;
                    emit(&b, (uint8_t)v);
                } else if (v >= -128 && v <= 127) {
                    uint8_t op = 0x83; if (!emit_rm(&b, pre, npre, rexW, &op, 1, A[i].ext, &ops[0], 0, 0, err, ec)) return 0;
                    emit(&b, (uint8_t)(int8_t)v);
                } else {
                    uint8_t op = 0x81; if (!emit_rm(&b, pre, npre, rexW, &op, 1, A[i].ext, &ops[0], 0, 0, err, ec)) return 0;
                    if (size == 2) emit16(&b, (uint16_t)v); else emit32(&b, (uint32_t)(int32_t)v);
                }
                return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
            }
            /* mem, reg (store) */
            if (ops[0].kind == O_MEM && ops[1].kind == O_REG) {
                int size = ops[1].reg_size;
                if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
                uint8_t op = (uint8_t)(A[i].store + (size == 1 ? 0 : 1));
                int fr = (size == 1 && ops[1].reg_idx >= 4 && !ops[1].reg_high8) ? 1 : 0;
                if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[1].reg_idx, &ops[0], fr, ops[1].reg_high8, err, ec)) return 0;
                return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
            }
            /* reg, reg/mem (load) */
            if (ops[0].kind == O_REG && (ops[1].kind == O_REG || ops[1].kind == O_MEM)) {
                int size = ops[0].reg_size;
                if (ops[1].kind == O_REG && ops[1].reg_size != size) return fail(err, ec, "alu register size mismatch");
                if (!gpr_prefixes(size, pre, &npre, &rexW, err, ec)) return 0;
                uint8_t op = (uint8_t)(A[i].load + (size == 1 ? 0 : 1));
                int fr = (size == 1 && ops[0].reg_idx >= 4 && !ops[0].reg_high8) ? 1 : 0;
                if (ops[1].kind == O_REG && size == 1 && ops[1].reg_idx >= 4 && !ops[1].reg_high8) fr = 1;
                if (!emit_rm(&b, pre, npre, rexW, &op, 1, ops[0].reg_idx, &ops[1], fr, ops[0].reg_high8, err, ec)) return 0;
                return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
            }
            return fail(err, ec, "unsupported alu form");
        }
    }

    /* ── bswap r32 / r64 (Intel SDM Vol. 2: 0F C8+rd / REX.W 0F C8+rd) ── */
    if (streqi(mn, "bswap")) {
        if (nop != 1 || ops[0].kind != O_REG || (ops[0].reg_size != 4 && ops[0].reg_size != 8))
            return fail(err, ec, "bswap requires a 32-bit or 64-bit general-purpose register");
        uint8_t rex = 0;
        if (ops[0].reg_size == 8) rex |= 0x48;
        if (ops[0].reg_idx >= 8) rex |= 0x41;
        if (rex) emit(&b, rex);
        emit(&b, 0x0F);
        emit(&b, (uint8_t)(0xC8 + (ops[0].reg_idx & 7)));
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    /* ── SSE int <-> float/double conversions (Intel SDM Vol. 2) ──
     * cvtsi2ss: F3 [REX] 0F 2A /r  (xmm, r/m32 | r/m64)
     * cvtsi2sd: F2 [REX] 0F 2A /r  (xmm, r/m32 | r/m64)
     * cvttss2si: F3 [REX] 0F 2C /r (r32 | r64, xmm/m32)
     * cvttsd2si: F2 [REX] 0F 2C /r (r32 | r64, xmm/m64) */
    if (streqi(mn, "cvtsi2ss") || streqi(mn, "cvtsi2sd")) {
        if (nop != 2 || ops[0].kind != O_REG || ops[0].reg_size != 16 ||
            (ops[1].kind != O_REG && ops[1].kind != O_MEM))
            return fail(err, ec, "cvtsi2ss/cvtsi2sd requires (xmm, r32/r64/mem)");
        int size = ops[1].kind == O_REG ? ops[1].reg_size : (ops[1].mem.size_hint ? ops[1].mem.size_hint : 4);
        if (size != 4 && size != 8)
            return fail(err, ec, "cvtsi2ss/cvtsi2sd source must be 32-bit or 64-bit");
        uint8_t pfx = streqi(mn, "cvtsi2ss") ? 0xF3 : 0xF2;
        uint8_t op[2] = { 0x0F, 0x2A };
        if (!emit_rm(&b, &pfx, 1, size == 8 ? 1 : 0, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }
    if (streqi(mn, "cvttss2si") || streqi(mn, "cvttsd2si")) {
        if (nop != 2 || ops[0].kind != O_REG || (ops[0].reg_size != 4 && ops[0].reg_size != 8) ||
            !(ops[1].kind == O_MEM || (ops[1].kind == O_REG && ops[1].reg_size == 16)))
            return fail(err, ec, "cvttss2si/cvttsd2si requires (r32/r64, xmm/mem)");
        uint8_t pfx = streqi(mn, "cvttss2si") ? 0xF3 : 0xF2;
        uint8_t op[2] = { 0x0F, 0x2C };
        if (!emit_rm(&b, &pfx, 1, ops[0].reg_size == 8 ? 1 : 0, op, 2, ops[0].reg_idx, &ops[1], 0, 0, err, ec)) return 0;
        return b.ok && b.n <= cap ? b.n : (size_t)fail(err, ec, "output buffer too small");
    }

    return fail(err, ec, "unknown mnemonic");
}

/* ── absolute jump builder ───────────────────────────────────────────────── */
size_t umf_asm_jmp_len(uint64_t at, uint64_t dest) {
    int64_t rel = (int64_t)dest - (int64_t)(at + 5);
    return (rel >= INT32_MIN && rel <= INT32_MAX) ? 5 : 14;
}

size_t umf_asm_make_jmp(uint64_t at, uint64_t dest, uint8_t* out, size_t cap) {
    size_t len = umf_asm_jmp_len(at, dest);
    if (cap < len) return 0;
    if (len == 5) {
        int64_t rel = (int64_t)dest - (int64_t)(at + 5);
        out[0] = 0xE9; out[1] = (uint8_t)rel; out[2] = (uint8_t)(rel >> 8);
        out[3] = (uint8_t)(rel >> 16); out[4] = (uint8_t)(rel >> 24);
    } else {
        out[0] = 0xFF; out[1] = 0x25; out[2] = out[3] = out[4] = out[5] = 0;
        for (int i = 0; i < 8; i++) out[6 + i] = (uint8_t)(dest >> (8 * i));
    }
    return len;
}
