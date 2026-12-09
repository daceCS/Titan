// SPDX-License-Identifier: GPL-2.0-or-later
// Decoded instruction kinds, shared by the interpreter (cpu.cpp) and the GUI's
// tracer (tools.cpp), which inspects each instruction before it executes.
#pragma once
#include <cstdint>

enum Op : uint8_t {
  OP_UNDECODED = 0,
  OP_RESERVED,
  OP_DROPOFF,
  OP_BADFETCH,
  OP_NOP,
  // SPECIAL
  OP_SLL, OP_SRL, OP_SRA, OP_SLLV, OP_SRLV, OP_SRAV,
  OP_MOVF, OP_MOVT, OP_JR, OP_JALR, OP_MOVZ, OP_MOVN,
  OP_SYSCALL, OP_BREAK,
  OP_MFHI, OP_MTHI, OP_MFLO, OP_MTLO,
  OP_MULT, OP_MULTU, OP_DIV, OP_DIVU,
  OP_ADD, OP_ADDU, OP_SUB, OP_SUBU, OP_AND, OP_OR, OP_XOR, OP_NOR, OP_SLT, OP_SLTU,
  OP_TGE, OP_TGEU, OP_TLT, OP_TLTU, OP_TEQ, OP_TNE,
  // REGIMM
  OP_BLTZ, OP_BGEZ, OP_BLTZAL, OP_BGEZAL,
  OP_TGEI, OP_TGEIU, OP_TLTI, OP_TLTIU, OP_TEQI, OP_TNEI,
  // I/J
  OP_J, OP_JAL, OP_BEQ, OP_BNE, OP_BLEZ, OP_BGTZ,
  OP_ADDI, OP_ADDIU, OP_SLTI, OP_SLTIU, OP_ANDI, OP_ORI, OP_XORI, OP_LUI,
  OP_LB, OP_LH, OP_LWL, OP_LW, OP_LBU, OP_LHU, OP_LWR,
  OP_SB, OP_SH, OP_SWL, OP_SW, OP_SWR, OP_LL, OP_SC,
  OP_LWC1, OP_LDC1, OP_SWC1, OP_SDC1,
  // SPECIAL2
  OP_MADD, OP_MADDU, OP_MUL, OP_MSUB, OP_MSUBU, OP_CLZ, OP_CLO,
  // COP0
  OP_MFC0, OP_MTC0, OP_ERET,
  // COP1
  OP_MFC1, OP_MTC1, OP_BC1F, OP_BC1T,
  OP_ADD_S, OP_SUB_S, OP_MUL_S, OP_DIV_S, OP_SQRT_S, OP_ABS_S, OP_MOV_S, OP_NEG_S,
  OP_ROUND_W_S, OP_TRUNC_W_S, OP_CEIL_W_S, OP_FLOOR_W_S,
  OP_MOVF_S, OP_MOVT_S, OP_MOVZ_S, OP_MOVN_S,
  OP_CVT_D_S, OP_CVT_W_S, OP_C_EQ_S, OP_C_LT_S, OP_C_LE_S,
  OP_ADD_D, OP_SUB_D, OP_MUL_D, OP_DIV_D, OP_SQRT_D, OP_ABS_D, OP_MOV_D, OP_NEG_D,
  OP_ROUND_W_D, OP_TRUNC_W_D, OP_CEIL_W_D, OP_FLOOR_W_D,
  OP_MOVF_D, OP_MOVT_D, OP_MOVZ_D, OP_MOVN_D,
  OP_CVT_S_D, OP_CVT_W_D, OP_C_EQ_D, OP_C_LT_D, OP_C_LE_D,
  OP_CVT_S_W, OP_CVT_D_W,
  // Fused sequences (superinstructions), formed only by CPU::decode.
  OP_LW_LB_MADD,  // lw d,imm(s); lb d2,imm2(s2); madd/mult d,d2 (x2: 1 = mult)
};
