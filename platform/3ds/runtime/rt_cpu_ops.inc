/* Every instruction, for one combination of register widths. Included by rt_cpu.c with SUFFIX, M8,
 * X8 and TABLE_NOW defined. */
#define OP(code) CAT(op_, code, SUFFIX):
#define NEXT() NEXT_IN(TABLE_NOW)

/* What an instruction costs: its cycles, and how many of them move a byte of work RAM. */
#define CLOCKS(cycles, bytes) (clocks -= (cycles) * 6 + (bytes) * 2)
#define MW (M8 ? 1 : 2)  /* bytes in a memory operand, and in an index one */
#define XW (X8 ? 1 : 2)

#define SETNZ8(r) (nz = (r) | (r) << 24)
#define SETNZ16(r) (nz = (r) | (r) << 16)
#define SETNZM(r) (M8 ? SETNZ8(r) : SETNZ16(r))
#define SETNZX(r) (X8 ? SETNZ8(r) : SETNZ16(r))

#define READM(ea) (M8 ? Read8(ea) : Read16(ea))
#define READX(ea) (X8 ? Read8(ea) : Read16(ea))
#define READM0(ea) (M8 ? Read8(ea) : Read16Zero(ea))
#define READX0(ea) (X8 ? Read8(ea) : Read16Zero(ea))
#define WRITEM(ea, r) do { if (M8) Write8(ea, r); else Write16(ea, r); } while (0)
#define WRITEX(ea, r) do { if (X8) Write8(ea, r); else Write16(ea, r); } while (0)
#define WRITEM0(ea, r) do { if (M8) Write8(ea, r); else Write16Zero(ea, r); } while (0)
/* Back where it was read from, high byte first: see SlowWrite16High. */
#define REWRITEM(ea, r) do { if (M8) Write8(ea, r); else Write16High(ea, r); } while (0)
#define REWRITEM0(ea, r) do { if (M8) Write8(ea, r); else Write16ZeroHigh(ea, r); } while (0)
#define WRITEX0(ea, r) do { if (X8) Write8(ea, r); else Write16Zero(ea, r); } while (0)

/* ---- addresses. D's low byte is hardly ever zero here, so its extra cycle is always charged. */
#define EA_DP uint32 ea = (d + OP8(1)) & 0xFFFF
#define EA_DPX uint32 ea = (d + OP8(1) + x) & 0xFFFF
#define EA_DPY uint32 ea = (d + OP8(1) + y) & 0xFFFF
#define EA_SR uint32 ea = (s + OP8(1)) & 0xFFFF
#define EA_ABS uint32 ea = db | OP16(1)
#define EA_ABSX uint32 ea = ((db | OP16(1)) + x) & 0xFFFFFF
#define EA_ABSY uint32 ea = ((db | OP16(1)) + y) & 0xFFFFFF
#define EA_LONG uint32 ea = OP24(1)
#define EA_LONGX uint32 ea = (OP24(1) + x) & 0xFFFFFF
#define EA_IND uint32 ea = db | Read16Zero((d + OP8(1)) & 0xFFFF)
#define EA_INDX uint32 ea = db | Read16Zero((d + OP8(1) + x) & 0xFFFF)
#define EA_INDY uint32 ea = ((db | Read16Zero((d + OP8(1)) & 0xFFFF)) + y) & 0xFFFFFF
#define EA_INDL uint32 ea = Read24Zero((d + OP8(1)) & 0xFFFF)
#define EA_INDLY uint32 ea = (Read24Zero((d + OP8(1)) & 0xFFFF) + y) & 0xFFFFFF
#define EA_SRIY uint32 ea = ((db | Read16Zero((s + OP8(1)) & 0xFFFF)) + y) & 0xFFFFFF

/* ---- what they do with the operand r */
#define DO_LDA(r) do { uint32 r_ = (r); a = M8 ? (a & 0xFF00) | r_ : r_; SETNZM(r_); } while (0)
#define DO_ORA(r) do { a |= (r); uint32 t_ = M8 ? a & 0xFF : a; SETNZM(t_); } while (0)
#define DO_AND(r) do { a &= (r) | (M8 ? 0xFF00u : 0u); uint32 t_ = M8 ? a & 0xFF : a; SETNZM(t_); } while (0)
#define DO_EOR(r) do { a ^= (r); uint32 t_ = M8 ? a & 0xFF : a; SETNZM(t_); } while (0)
#define DO_ADD(r, subtract) do { \
        uint32 m_ = (r), a_ = M8 ? a & 0xFF : a, t_; \
        if (UNLIKELY(C.p & RT_P_D)) { \
            uint32 packed_ = AddDecimal(a_, m_, c, M8 ? 2 : 4, subtract); \
            c = packed_ >> 16 & 1; \
            v = packed_ >> 2 & 0x8000; \
            t_ = packed_ & 0xFFFF; \
        } else { \
            t_ = a_ + m_ + c; \
            v = ~(a_ ^ m_) & (a_ ^ t_); \
            if (M8) \
                v <<= 8; \
            c = t_ >> (M8 ? 8 : 16); \
            t_ = M8 ? t_ & 0xFF : t_ & 0xFFFF; \
        } \
        a = M8 ? (a & 0xFF00) | t_ : t_; \
        SETNZM(t_); \
    } while (0)
#define DO_ADC(r) DO_ADD(r, false)
#define DO_SBC(r) DO_ADD((r) ^ (M8 ? 0xFFu : 0xFFFFu), true)
#define DO_CMP(r) do { \
        uint32 t_ = (M8 ? a & 0xFF : a) + ((r) ^ (M8 ? 0xFFu : 0xFFFFu)) + 1; \
        c = t_ >> (M8 ? 8 : 16); \
        t_ = M8 ? t_ & 0xFF : t_ & 0xFFFF; \
        SETNZM(t_); \
    } while (0)
#define DO_CPR(reg, r) do { \
        uint32 t_ = (reg) + ((r) ^ (X8 ? 0xFFu : 0xFFFFu)) + 1; \
        c = t_ >> (X8 ? 8 : 16); \
        t_ = X8 ? t_ & 0xFF : t_ & 0xFFFF; \
        SETNZX(t_); \
    } while (0)
#define DO_LDX(r) do { x = (r); SETNZX(x); } while (0)
#define DO_LDY(r) do { y = (r); SETNZX(y); } while (0)
#define DO_BIT(r) do { \
        uint32 m_ = (r); \
        nz = (M8 ? m_ << 24 : m_ << 16) & 0x80000000u; \
        nz |= (a & m_) != 0; \
        v = M8 ? m_ << 9 : m_ << 1; \
    } while (0)

/* ---- families */
#define ALU(name, imm, dp, dpx, abso, absx, absy, lng, lngx, ind, indx, indy, indl, indly, sr, sriy) \
    OP(imm) { uint32 r = M8 ? OP8(1) : OP16(1); ADVANCE(1 + MW); CLOCKS(1 + MW, 0); name(r); NEXT(); } \
    OP(dp) { EA_DP; ADVANCE(2); CLOCKS(3 + MW, MW); name(READM0(ea)); NEXT(); } \
    OP(dpx) { EA_DPX; ADVANCE(2); CLOCKS(4 + MW, MW); name(READM0(ea)); NEXT(); } \
    OP(abso) { EA_ABS; ADVANCE(3); CLOCKS(3 + MW, MW); name(READM(ea)); NEXT(); } \
    OP(absx) { EA_ABSX; ADVANCE(3); CLOCKS(2 + XW + MW, MW); name(READM(ea)); NEXT(); } \
    OP(absy) { EA_ABSY; ADVANCE(3); CLOCKS(2 + XW + MW, MW); name(READM(ea)); NEXT(); } \
    OP(lng) { EA_LONG; ADVANCE(4); CLOCKS(4 + MW, MW); name(READM(ea)); NEXT(); } \
    OP(lngx) { EA_LONGX; ADVANCE(4); CLOCKS(4 + MW, MW); name(READM(ea)); NEXT(); } \
    OP(ind) { EA_IND; ADVANCE(2); CLOCKS(5 + MW, 2 + MW); name(READM(ea)); NEXT(); } \
    OP(indx) { EA_INDX; ADVANCE(2); CLOCKS(6 + MW, 2 + MW); name(READM(ea)); NEXT(); } \
    OP(indy) { EA_INDY; ADVANCE(2); CLOCKS(4 + XW + MW, 2 + MW); name(READM(ea)); NEXT(); } \
    OP(indl) { EA_INDL; ADVANCE(2); CLOCKS(6 + MW, 3 + MW); name(READM(ea)); NEXT(); } \
    OP(indly) { EA_INDLY; ADVANCE(2); CLOCKS(6 + MW, 3 + MW); name(READM(ea)); NEXT(); } \
    OP(sr) { EA_SR; ADVANCE(2); CLOCKS(3 + MW, MW); name(READM0(ea)); NEXT(); } \
    OP(sriy) { EA_SRIY; ADVANCE(2); CLOCKS(6 + MW, 2 + MW); name(READM(ea)); NEXT(); }

ALU(DO_ORA, 09, 05, 15, 0D, 1D, 19, 0F, 1F, 12, 01, 11, 07, 17, 03, 13)
ALU(DO_AND, 29, 25, 35, 2D, 3D, 39, 2F, 3F, 32, 21, 31, 27, 37, 23, 33)
ALU(DO_EOR, 49, 45, 55, 4D, 5D, 59, 4F, 5F, 52, 41, 51, 47, 57, 43, 53)
ALU(DO_ADC, 69, 65, 75, 6D, 7D, 79, 6F, 7F, 72, 61, 71, 67, 77, 63, 73)
ALU(DO_LDA, A9, A5, B5, AD, BD, B9, AF, BF, B2, A1, B1, A7, B7, A3, B3)
ALU(DO_CMP, C9, C5, D5, CD, DD, D9, CF, DF, D2, C1, D1, C7, D7, C3, D3)
ALU(DO_SBC, E9, E5, F5, ED, FD, F9, EF, FF, F2, E1, F1, E7, F7, E3, F3)

/* STA */
OP(85) { EA_DP; ADVANCE(2); CLOCKS(3 + MW, MW); WRITEM0(ea, a); NEXT(); }
OP(95) { EA_DPX; ADVANCE(2); CLOCKS(4 + MW, MW); WRITEM0(ea, a); NEXT(); }
OP(8D) { EA_ABS; ADVANCE(3); CLOCKS(3 + MW, MW); WRITEM(ea, a); NEXT(); }
OP(9D) { EA_ABSX; ADVANCE(3); CLOCKS(4 + MW, MW); WRITEM(ea, a); NEXT(); }
OP(99) { EA_ABSY; ADVANCE(3); CLOCKS(4 + MW, MW); WRITEM(ea, a); NEXT(); }
OP(8F) { EA_LONG; ADVANCE(4); CLOCKS(4 + MW, MW); WRITEM(ea, a); NEXT(); }
OP(9F) { EA_LONGX; ADVANCE(4); CLOCKS(4 + MW, MW); WRITEM(ea, a); NEXT(); }
OP(92) { EA_IND; ADVANCE(2); CLOCKS(5 + MW, 2 + MW); WRITEM(ea, a); NEXT(); }
OP(81) { EA_INDX; ADVANCE(2); CLOCKS(6 + MW, 2 + MW); WRITEM(ea, a); NEXT(); }
OP(91) { EA_INDY; ADVANCE(2); CLOCKS(6 + MW, 2 + MW); WRITEM(ea, a); NEXT(); }
OP(87) { EA_INDL; ADVANCE(2); CLOCKS(6 + MW, 3 + MW); WRITEM(ea, a); NEXT(); }
OP(97) { EA_INDLY; ADVANCE(2); CLOCKS(6 + MW, 3 + MW); WRITEM(ea, a); NEXT(); }
OP(83) { EA_SR; ADVANCE(2); CLOCKS(3 + MW, MW); WRITEM0(ea, a); NEXT(); }
OP(93) { EA_SRIY; ADVANCE(2); CLOCKS(6 + MW, 2 + MW); WRITEM(ea, a); NEXT(); }

/* STZ */
OP(64) { EA_DP; ADVANCE(2); CLOCKS(3 + MW, MW); WRITEM0(ea, 0); NEXT(); }
OP(74) { EA_DPX; ADVANCE(2); CLOCKS(4 + MW, MW); WRITEM0(ea, 0); NEXT(); }
OP(9C) { EA_ABS; ADVANCE(3); CLOCKS(3 + MW, MW); WRITEM(ea, 0); NEXT(); }
OP(9E) { EA_ABSX; ADVANCE(3); CLOCKS(4 + MW, MW); WRITEM(ea, 0); NEXT(); }

/* X and Y */
OP(A2) { uint32 r = X8 ? OP8(1) : OP16(1); ADVANCE(1 + XW); CLOCKS(1 + XW, 0); DO_LDX(r); NEXT(); }
OP(A6) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); DO_LDX(READX0(ea)); NEXT(); }
OP(B6) { EA_DPY; ADVANCE(2); CLOCKS(4 + XW, XW); DO_LDX(READX0(ea)); NEXT(); }
OP(AE) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); DO_LDX(READX(ea)); NEXT(); }
OP(BE) { EA_ABSY; ADVANCE(3); CLOCKS(2 + XW + XW, XW); DO_LDX(READX(ea)); NEXT(); }
OP(A0) { uint32 r = X8 ? OP8(1) : OP16(1); ADVANCE(1 + XW); CLOCKS(1 + XW, 0); DO_LDY(r); NEXT(); }
OP(A4) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); DO_LDY(READX0(ea)); NEXT(); }
OP(B4) { EA_DPX; ADVANCE(2); CLOCKS(4 + XW, XW); DO_LDY(READX0(ea)); NEXT(); }
OP(AC) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); DO_LDY(READX(ea)); NEXT(); }
OP(BC) { EA_ABSX; ADVANCE(3); CLOCKS(2 + XW + XW, XW); DO_LDY(READX(ea)); NEXT(); }
OP(86) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); WRITEX0(ea, x); NEXT(); }
OP(96) { EA_DPY; ADVANCE(2); CLOCKS(4 + XW, XW); WRITEX0(ea, x); NEXT(); }
OP(8E) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); WRITEX(ea, x); NEXT(); }
OP(84) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); WRITEX0(ea, y); NEXT(); }
OP(94) { EA_DPX; ADVANCE(2); CLOCKS(4 + XW, XW); WRITEX0(ea, y); NEXT(); }
OP(8C) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); WRITEX(ea, y); NEXT(); }
OP(E0) { uint32 r = X8 ? OP8(1) : OP16(1); ADVANCE(1 + XW); CLOCKS(1 + XW, 0); DO_CPR(x, r); NEXT(); }
OP(E4) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); DO_CPR(x, READX0(ea)); NEXT(); }
OP(EC) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); DO_CPR(x, READX(ea)); NEXT(); }
OP(C0) { uint32 r = X8 ? OP8(1) : OP16(1); ADVANCE(1 + XW); CLOCKS(1 + XW, 0); DO_CPR(y, r); NEXT(); }
OP(C4) { EA_DP; ADVANCE(2); CLOCKS(3 + XW, XW); DO_CPR(y, READX0(ea)); NEXT(); }
OP(CC) { EA_ABS; ADVANCE(3); CLOCKS(3 + XW, XW); DO_CPR(y, READX(ea)); NEXT(); }

#define XMASK (X8 ? 0xFFu : 0xFFFFu)
OP(E8) { x = (x + 1) & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(x); NEXT(); }
OP(CA) { x = (x - 1) & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(x); NEXT(); }
OP(C8) { y = (y + 1) & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(y); NEXT(); }
OP(88) { y = (y - 1) & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(y); NEXT(); }

/* BIT */
OP(89) { uint32 r = a & (M8 ? OP8(1) : OP16(1)); ADVANCE(1 + MW); CLOCKS(1 + MW, 0);
         nz = (nz & 0x80000000u) | (r != 0); NEXT(); }
OP(24) { EA_DP; ADVANCE(2); CLOCKS(3 + MW, MW); DO_BIT(READM0(ea)); NEXT(); }
OP(34) { EA_DPX; ADVANCE(2); CLOCKS(4 + MW, MW); DO_BIT(READM0(ea)); NEXT(); }
OP(2C) { EA_ABS; ADVANCE(3); CLOCKS(3 + MW, MW); DO_BIT(READM(ea)); NEXT(); }
OP(3C) { EA_ABSX; ADVANCE(3); CLOCKS(2 + XW + MW, MW); DO_BIT(READM(ea)); NEXT(); }

/* Read, change and write back */
#define MMASK (M8 ? 0xFFu : 0xFFFFu)
#define MTOP (M8 ? 7 : 15)
#define DO_ASL(r) do { c = (r) >> MTOP; (r) = (r) << 1 & MMASK; SETNZM(r); } while (0)
#define DO_LSR(r) do { c = (r) & 1; (r) >>= 1; SETNZM(r); } while (0)
#define DO_ROL(r) do { uint32 t_ = (r) << 1 | c; c = (r) >> MTOP; (r) = t_ & MMASK; SETNZM(r); } while (0)
#define DO_ROR(r) do { uint32 t_ = (r) >> 1 | c << MTOP; c = (r) & 1; (r) = t_; SETNZM(r); } while (0)
#define DO_INC(r) do { (r) = ((r) + 1) & MMASK; SETNZM(r); } while (0)
#define DO_DEC(r) do { (r) = ((r) - 1) & MMASK; SETNZM(r); } while (0)
#define DO_TSB(r) do { nz = (nz & 0x80000000u) | ((a & (r) & MMASK) != 0); (r) |= a & MMASK; } while (0)
#define DO_TRB(r) do { nz = (nz & 0x80000000u) | ((a & (r) & MMASK) != 0); (r) &= ~a & MMASK; } while (0)

#define RMW_DP(name, code) \
    OP(code) { EA_DP; ADVANCE(2); CLOCKS(4 + 2 * MW, 2 * MW); uint32 r = READM0(ea); name(r); REWRITEM0(ea, r); NEXT(); }
#define RMW_DPX(name, code) \
    OP(code) { EA_DPX; ADVANCE(2); CLOCKS(5 + 2 * MW, 2 * MW); uint32 r = READM0(ea); name(r); REWRITEM0(ea, r); NEXT(); }
#define RMW_ABS(name, code) \
    OP(code) { EA_ABS; ADVANCE(3); CLOCKS(4 + 2 * MW, 2 * MW); uint32 r = READM(ea); name(r); REWRITEM(ea, r); NEXT(); }
#define RMW_ABSX(name, code) \
    OP(code) { EA_ABSX; ADVANCE(3); CLOCKS(5 + 2 * MW, 2 * MW); uint32 r = READM(ea); name(r); REWRITEM(ea, r); NEXT(); }
#define RMW_A(name, code) \
    OP(code) { uint32 r = M8 ? a & 0xFF : a; ADVANCE(1); CLOCKS(2, 0); name(r); \
               a = M8 ? (a & 0xFF00) | r : r; NEXT(); }

RMW_A(DO_ASL, 0A) RMW_DP(DO_ASL, 06) RMW_DPX(DO_ASL, 16) RMW_ABS(DO_ASL, 0E) RMW_ABSX(DO_ASL, 1E)
RMW_A(DO_LSR, 4A) RMW_DP(DO_LSR, 46) RMW_DPX(DO_LSR, 56) RMW_ABS(DO_LSR, 4E) RMW_ABSX(DO_LSR, 5E)
RMW_A(DO_ROL, 2A) RMW_DP(DO_ROL, 26) RMW_DPX(DO_ROL, 36) RMW_ABS(DO_ROL, 2E) RMW_ABSX(DO_ROL, 3E)
RMW_A(DO_ROR, 6A) RMW_DP(DO_ROR, 66) RMW_DPX(DO_ROR, 76) RMW_ABS(DO_ROR, 6E) RMW_ABSX(DO_ROR, 7E)
RMW_A(DO_INC, 1A) RMW_DP(DO_INC, E6) RMW_DPX(DO_INC, F6) RMW_ABS(DO_INC, EE) RMW_ABSX(DO_INC, FE)
RMW_A(DO_DEC, 3A) RMW_DP(DO_DEC, C6) RMW_DPX(DO_DEC, D6) RMW_ABS(DO_DEC, CE) RMW_ABSX(DO_DEC, DE)
RMW_DP(DO_TSB, 04) RMW_ABS(DO_TSB, 0C) RMW_DP(DO_TRB, 14) RMW_ABS(DO_TRB, 1C)

/* Between registers */
OP(AA) { x = a & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(x); NEXT(); }
OP(A8) { y = a & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(y); NEXT(); }
OP(8A) { uint32 r = M8 ? x & 0xFF : x; ADVANCE(1); CLOCKS(2, 0); DO_LDA(r); NEXT(); }
OP(98) { uint32 r = M8 ? y & 0xFF : y; ADVANCE(1); CLOCKS(2, 0); DO_LDA(r); NEXT(); }
OP(9B) { y = x; ADVANCE(1); CLOCKS(2, 0); SETNZX(y); NEXT(); }
OP(BB) { x = y; ADVANCE(1); CLOCKS(2, 0); SETNZX(x); NEXT(); }
OP(BA) { x = s & XMASK; ADVANCE(1); CLOCKS(2, 0); SETNZX(x); NEXT(); }
OP(9A) { s = x; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(1B) { s = a; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(3B) { a = s; ADVANCE(1); CLOCKS(2, 0); SETNZ16(a); NEXT(); }
OP(5B) { d = a; ADVANCE(1); CLOCKS(2, 0); SETNZ16(d); NEXT(); }
OP(7B) { a = d; ADVANCE(1); CLOCKS(2, 0); SETNZ16(a); NEXT(); }
OP(EB) { a = (a >> 8 | a << 8) & 0xFFFF; ADVANCE(1); CLOCKS(3, 0); uint32 r = a & 0xFF; SETNZ8(r); NEXT(); }

/* The stack. s points at the next free byte. */
#define PUSH8(r) do { Write8(s, r); s = (s - 1) & 0xFFFF; } while (0)
#define PUSH16(r) do { s = (s - 1) & 0xFFFF; Write16ZeroHigh(s, r); s = (s - 1) & 0xFFFF; } while (0)
#define POP8(r) do { s = (s + 1) & 0xFFFF; (r) = Read8(s); } while (0)
#define POP16(r) do { (r) = Read16Zero((s + 1) & 0xFFFF); s = (s + 2) & 0xFFFF; } while (0)

OP(48) { ADVANCE(1); CLOCKS(2 + MW, MW); if (M8) PUSH8(a); else PUSH16(a); NEXT(); }
OP(DA) { ADVANCE(1); CLOCKS(2 + XW, XW); if (X8) PUSH8(x); else PUSH16(x); NEXT(); }
OP(5A) { ADVANCE(1); CLOCKS(2 + XW, XW); if (X8) PUSH8(y); else PUSH16(y); NEXT(); }
OP(68) { uint32 r; ADVANCE(1); CLOCKS(3 + MW, MW); if (M8) POP8(r); else POP16(r); DO_LDA(r); NEXT(); }
OP(FA) { ADVANCE(1); CLOCKS(3 + XW, XW); if (X8) POP8(x); else POP16(x); SETNZX(x); NEXT(); }
OP(7A) { ADVANCE(1); CLOCKS(3 + XW, XW); if (X8) POP8(y); else POP16(y); SETNZX(y); NEXT(); }
OP(8B) { ADVANCE(1); CLOCKS(3, 1); PUSH8(db >> 16); NEXT(); }
OP(AB) { uint32 r; ADVANCE(1); CLOCKS(4, 1); POP8(r); db = r << 16; SETNZ8(r); NEXT(); }
OP(4B) { ADVANCE(1); CLOCKS(3, 1); PUSH8(pb); NEXT(); }
OP(0B) { ADVANCE(1); CLOCKS(4, 2); PUSH16(d); NEXT(); }
OP(2B) { ADVANCE(1); CLOCKS(5, 2); POP16(d); SETNZ16(d); NEXT(); }
OP(F4) { uint32 r = OP16(1); ADVANCE(3); CLOCKS(5, 2); PUSH16(r); NEXT(); }
OP(D4) { EA_DP; ADVANCE(2); CLOCKS(7, 4); uint32 r = Read16Zero(ea); PUSH16(r); NEXT(); }
OP(62) { uint32 r = OP16(1); ADVANCE(3); CLOCKS(6, 2); r = (GUEST_PC() + r) & 0xFFFF; PUSH16(r); NEXT(); }
OP(08) { uint32 r = PACK_P() | (M8 ? RT_P_M : 0) | (X8 ? RT_P_X : 0); ADVANCE(1); CLOCKS(3, 1); PUSH8(r); NEXT(); }
OP(28) { uint32 r; ADVANCE(1); CLOCKS(4, 1); POP8(r); UNPACK_P(r);
         if (LIKELY((r & (RT_P_M | RT_P_X)) == ((M8 ? RT_P_M : 0) | (X8 ? RT_P_X : 0)))) NEXT();
         goto widths_changed; }

/* Flags. REP #$20 and SEP #$20 are the game's most frequent instructions after loads. */
OP(C2) {
    uint32 r = OP8(1);
    ADVANCE(2);
    CLOCKS(3, 0);
    if (LIKELY(r == RT_P_M)) {
        if (!M8)
            NEXT();
        C.p &= (uint8)~RT_P_M;
        NEXT_IN(kTables[X8]);
    }
    r = (PACK_P() | (C.p & (RT_P_M | RT_P_X))) & ~r;
    UNPACK_P(r);
    goto widths_changed;
}
OP(E2) {
    uint32 r = OP8(1);
    ADVANCE(2);
    CLOCKS(3, 0);
    if (LIKELY(r == RT_P_M)) {
        if (M8)
            NEXT();
        C.p |= RT_P_M;
        NEXT_IN(kTables[2 | X8]);
    }
    r |= PACK_P() | (C.p & (RT_P_M | RT_P_X));
    UNPACK_P(r);
    goto widths_changed;
}
OP(18) { c = 0; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(38) { c = 1; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(B8) { v = 0; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(58) { C.p &= (uint8)~RT_P_I; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(78) { C.p |= RT_P_I; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(D8) { C.p &= (uint8)~RT_P_D; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(F8) { C.p |= RT_P_D; ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(FB) {  /* only reset code gets here: emulation mode itself isn't done beyond the widths */
    uint32 was = C.emulation;
    ADVANCE(1);
    CLOCKS(2, 0);
    C.emulation = c != 0;
    c = was;
    if (C.emulation || was) {
        C.p |= RT_P_M | RT_P_X;
        if (C.emulation)
            s = 0x100 | (s & 0xFF);
    }
    goto widths_changed;
}

/* Going somewhere else. These look at the clock. */
#define JUMPED() do { if (UNLIKELY(clocks <= 0)) goto stop; NEXT(); } while (0)
#define BRANCH(code, test) \
    OP(code) { \
        int32 to = (int8)OP8(1); \
        ADVANCE(2); \
        if (test) { \
            CLOCKS(3, 0); \
            ADVANCE(to); \
            JUMPED(); \
        } \
        CLOCKS(2, 0); \
        NEXT(); \
    }
BRANCH(10, (int32)nz >= 0)
BRANCH(30, (int32)nz < 0)
BRANCH(50, !(v & 0x8000))
BRANCH(70, v & 0x8000)
BRANCH(90, !c)
BRANCH(B0, c)
BRANCH(D0, nz & 0xFFFF)
BRANCH(F0, !(nz & 0xFFFF))
BRANCH(80, 1)
OP(82) { uint32 to = OP16(1); ADVANCE(3); CLOCKS(4, 0); SET_PC(GUEST_PC() + to); JUMPED(); }
OP(4C) { uint32 to = OP16(1); CLOCKS(3, 0); SET_PC(to); JUMPED(); }
OP(5C) { uint32 to = OP24(1); CLOCKS(4, 0); pb = to >> 16; SET_BANK(to); SET_PC(to); JUMPED(); }
OP(6C) { uint32 to = Read16Zero(OP16(1)); CLOCKS(5, 0); SET_PC(to); JUMPED(); }
OP(7C) { uint32 at = (OP16(1) + x) & 0xFFFF; CLOCKS(6, 0);
         uint32 to = Read8(pb << 16 | at) | Read8(pb << 16 | ((at + 1) & 0xFFFF)) << 8; SET_PC(to); JUMPED(); }
OP(DC) { uint32 to = Read24Zero(OP16(1)); CLOCKS(6, 0); pb = to >> 16; SET_BANK(to); SET_PC(to); JUMPED(); }
OP(20) { uint32 to = OP16(1); ADVANCE(2); CLOCKS(6, 2); uint32 r = GUEST_PC(); PUSH16(r); SET_PC(to); JUMPED(); }
OP(FC) { uint32 at = (OP16(1) + x) & 0xFFFF; ADVANCE(2); CLOCKS(8, 2); uint32 r = GUEST_PC(); PUSH16(r);
         uint32 to = Read8(pb << 16 | at) | Read8(pb << 16 | ((at + 1) & 0xFFFF)) << 8; SET_PC(to); JUMPED(); }
OP(22) { uint32 to = OP24(1); ADVANCE(3); CLOCKS(8, 3); uint32 r = GUEST_PC(); PUSH8(pb); PUSH16(r);
         pb = to >> 16; SET_BANK(to); SET_PC(to); JUMPED(); }
OP(60) { uint32 to; CLOCKS(6, 2); POP16(to); SET_PC(to + 1); JUMPED(); }
OP(6B) { uint32 to; CLOCKS(6, 3); POP16(to); POP8(pb); to = (to + 1) & 0xFFFF; SET_BANK(to); SET_PC(to); JUMPED(); }
OP(40) { uint32 r, to; CLOCKS(7, 4); POP8(r); POP16(to); POP8(pb); UNPACK_P(r); SET_BANK(to); SET_PC(to);
         goto widths_changed; }

/* Block moves: a byte at a time, as far as the clock allows. The registers say where it got to. */
#define MOVE(code, step) \
    OP(code) { \
        uint32 to = OP8(1) << 16, from = OP8(2) << 16; \
        db = to; \
        do { \
            uint32 r = Read8(from | x); \
            Write8(to | y, r); \
            x = (x + (step)) & XMASK; \
            y = (y + (step)) & XMASK; \
            a = (a - 1) & 0xFFFF; \
            CLOCKS(7, 2); \
        } while (a != 0xFFFF && clocks > 0); \
        if (a == 0xFFFF) \
            ADVANCE(3); \
        JUMPED(); \
    }
MOVE(54, 1u)
MOVE(44, ~0u)

/* The rest */
OP(EA) { ADVANCE(1); CLOCKS(2, 0); NEXT(); }
OP(42) {
    uint32 number = OP8(1);
    ADVANCE(2);
    CLOCKS(2, 0);
    SAVE();
    RtTrap((uint8)number);
    LOAD();
    goto widths_changed;
}
OP(CB) { ADVANCE(1); if (clocks > 0) clocks = 0; goto stop; }  /* WAI: until the next interrupt */
OP(DB) { if (clocks > 0) clocks = 0; goto stop; }              /* STP: for good */
#define SOFT(code, vector) \
    OP(code) { \
        ADVANCE(2); \
        CLOCKS(8, 4); \
        uint32 r = GUEST_PC(); \
        PUSH8(pb); \
        PUSH16(r); \
        r = PACK_P() | (M8 ? RT_P_M : 0) | (X8 ? RT_P_X : 0); \
        PUSH8(r); \
        C.p = (uint8)((C.p | RT_P_I) & ~RT_P_D); \
        pb = 0; \
        uint32 to = Read16Zero(vector); \
        SET_BANK(to); \
        SET_PC(to); \
        JUMPED(); \
    }
SOFT(00, 0xFFE6)
SOFT(02, 0xFFE4)

#undef OP
#undef NEXT
#undef CLOCKS
#undef MW
#undef XW
#undef SETNZ8
#undef SETNZ16
#undef SETNZM
#undef SETNZX
#undef READM
#undef READX
#undef READM0
#undef READX0
#undef WRITEM
#undef WRITEX
#undef WRITEM0
#undef WRITEX0
#undef REWRITEM
#undef REWRITEM0
#undef EA_DP
#undef EA_DPX
#undef EA_DPY
#undef EA_SR
#undef EA_ABS
#undef EA_ABSX
#undef EA_ABSY
#undef EA_LONG
#undef EA_LONGX
#undef EA_IND
#undef EA_INDX
#undef EA_INDY
#undef EA_INDL
#undef EA_INDLY
#undef EA_SRIY
#undef DO_LDA
#undef DO_ORA
#undef DO_AND
#undef DO_EOR
#undef DO_ADD
#undef DO_ADC
#undef DO_SBC
#undef DO_CMP
#undef DO_CPR
#undef DO_LDX
#undef DO_LDY
#undef DO_BIT
#undef ALU
#undef XMASK
#undef MMASK
#undef MTOP
#undef DO_ASL
#undef DO_LSR
#undef DO_ROL
#undef DO_ROR
#undef DO_INC
#undef DO_DEC
#undef DO_TSB
#undef DO_TRB
#undef RMW_DP
#undef RMW_DPX
#undef RMW_ABS
#undef RMW_ABSX
#undef RMW_A
#undef PUSH8
#undef PUSH16
#undef POP8
#undef POP16
#undef JUMPED
#undef BRANCH
#undef MOVE
#undef SOFT
#undef SUFFIX
#undef M8
#undef X8
#undef TABLE_NOW
