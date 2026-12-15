#include "code_effects.hpp"

#include <Zydis/Zydis.h>

#include <cstdio>
#include <cstdlib>

namespace hx {

bool mnemonic_is_flag_neutral(uint16_t m) noexcept {
    switch (m) {
        // Integer moves and address computation: never touch flags.
        case ZYDIS_MNEMONIC_MOV:
        case ZYDIS_MNEMONIC_MOVZX:
        case ZYDIS_MNEMONIC_MOVSX:
        case ZYDIS_MNEMONIC_MOVSXD:
        case ZYDIS_MNEMONIC_LEA:
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_ENDBR64:
        case ZYDIS_MNEMONIC_ENDBR32:
        case ZYDIS_MNEMONIC_PUSH:
        case ZYDIS_MNEMONIC_POP:
        case ZYDIS_MNEMONIC_XCHG:
        // Conditional set/move read flags but do not write them. Zydis uses the
        // canonical spellings (SETZ for sete, SETNZ for setne, SETNBE for seta, ...).
        case ZYDIS_MNEMONIC_SETO:   case ZYDIS_MNEMONIC_SETNO:
        case ZYDIS_MNEMONIC_SETB:   case ZYDIS_MNEMONIC_SETNB:
        case ZYDIS_MNEMONIC_SETZ:   case ZYDIS_MNEMONIC_SETNZ:
        case ZYDIS_MNEMONIC_SETBE:  case ZYDIS_MNEMONIC_SETNBE:
        case ZYDIS_MNEMONIC_SETS:   case ZYDIS_MNEMONIC_SETNS:
        case ZYDIS_MNEMONIC_SETP:   case ZYDIS_MNEMONIC_SETNP:
        case ZYDIS_MNEMONIC_SETL:   case ZYDIS_MNEMONIC_SETNL:
        case ZYDIS_MNEMONIC_SETLE:  case ZYDIS_MNEMONIC_SETNLE:
        case ZYDIS_MNEMONIC_CMOVO:  case ZYDIS_MNEMONIC_CMOVNO:
        case ZYDIS_MNEMONIC_CMOVB:  case ZYDIS_MNEMONIC_CMOVNB:
        case ZYDIS_MNEMONIC_CMOVZ:  case ZYDIS_MNEMONIC_CMOVNZ:
        case ZYDIS_MNEMONIC_CMOVBE: case ZYDIS_MNEMONIC_CMOVNBE:
        case ZYDIS_MNEMONIC_CMOVS:  case ZYDIS_MNEMONIC_CMOVNS:
        case ZYDIS_MNEMONIC_CMOVP:  case ZYDIS_MNEMONIC_CMOVNP:
        case ZYDIS_MNEMONIC_CMOVL:  case ZYDIS_MNEMONIC_CMOVNL:
        case ZYDIS_MNEMONIC_CMOVLE: case ZYDIS_MNEMONIC_CMOVNLE:
        // SSE/AVX moves: no EFLAGS effect.
        case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVUPS:
        case ZYDIS_MNEMONIC_MOVAPD: case ZYDIS_MNEMONIC_MOVUPD:
        case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVDQU:
        case ZYDIS_MNEMONIC_MOVSS:  case ZYDIS_MNEMONIC_MOVSD:
            return true;
        default:
            return false;
    }
}

namespace {

bool is_rsp(uint16_t reg) noexcept {
    return reg == ZYDIS_REGISTER_RSP || reg == ZYDIS_REGISTER_ESP || reg == ZYDIS_REGISTER_SP;
}

bool is_push(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_PUSH || m == ZYDIS_MNEMONIC_PUSHF ||
           m == ZYDIS_MNEMONIC_PUSHFD || m == ZYDIS_MNEMONIC_PUSHFQ ||
           m == ZYDIS_MNEMONIC_PUSHA || m == ZYDIS_MNEMONIC_PUSHAD;
}

bool is_pop(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_POP || m == ZYDIS_MNEMONIC_POPF ||
           m == ZYDIS_MNEMONIC_POPFD || m == ZYDIS_MNEMONIC_POPFQ ||
           m == ZYDIS_MNEMONIC_POPA || m == ZYDIS_MNEMONIC_POPAD;
}

bool is_control_transfer(ZydisMnemonic m) noexcept {
    return m == ZYDIS_MNEMONIC_CALL || m == ZYDIS_MNEMONIC_RET ||
           m == ZYDIS_MNEMONIC_LEAVE ||
           m == ZYDIS_MNEMONIC_INT || m == ZYDIS_MNEMONIC_INT3 ||
           m == ZYDIS_MNEMONIC_INT1 || m == ZYDIS_MNEMONIC_IRET ||
           m == ZYDIS_MNEMONIC_IRETD || m == ZYDIS_MNEMONIC_IRETQ;
}

} // namespace

CodeEffects analyze_code(const uint8_t* code, size_t length) {
    CodeEffects effects;
    if (!code || length == 0) { effects.decoded = false; effects.detail = "no bytes"; return effects; }
    // Start neutral; any non-neutral instruction flips this to true. An
    // undecodable/empty sequence keeps the conservative true default above.
    effects.writesFlags = false;

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    size_t offset = 0;
    int pushes = 0, pops = 0;
    bool sawInstruction = false;
    while (offset < length) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, code + offset, length - offset, &ins, ops))) {
            effects.decoded = false;
            effects.detail = "an instruction could not be decoded";
            return effects;
        }
        sawInstruction = true;

        if (!mnemonic_is_flag_neutral(ins.mnemonic)) {
            effects.writesFlags = true;
            if (effects.detail.empty()) effects.detail = "changes CPU flags";
        }

        const auto mnemonic = static_cast<ZydisMnemonic>(ins.mnemonic);
        if (is_push(mnemonic)) { ++pushes; effects.touchesStack = true; }
        if (is_pop(mnemonic)) { ++pops; effects.touchesStack = true; }
        if (is_control_transfer(mnemonic)) {
            effects.hasControlTransfer = true;
            effects.touchesStack = true;
            effects.stackBalanced = false;
            if (effects.detail.empty()) effects.detail = "calls, returns, or otherwise changes the stack";
        }

        for (ZyanU8 i = 0; i < ins.operand_count_visible; ++i) {
            const auto& op = ops[i];
            if (op.type == ZYDIS_OPERAND_TYPE_REGISTER && is_rsp(op.reg.value) &&
                (op.actions & (ZYDIS_OPERAND_ACTION_WRITE | ZYDIS_OPERAND_ACTION_CONDWRITE))) {
                effects.writesRsp = true;
                effects.touchesStack = true;
                effects.stackBalanced = false;
                if (effects.detail.empty()) effects.detail = "writes the stack pointer";
            }
        }

        offset += ins.length;
    }

    if (!sawInstruction) { effects.decoded = false; effects.detail = "no instructions"; return effects; }
    if (pushes != pops) {
        effects.stackBalanced = false;
        if (effects.detail.empty())
            effects.detail = "unbalanced push/pop (" + std::to_string(pushes) + " pushed, " +
                             std::to_string(pops) + " popped)";
    }
    return effects;
}

namespace {

bool is_rsp_operand(const ZydisDecodedOperand& op) noexcept {
    return op.type == ZYDIS_OPERAND_TYPE_REGISTER && is_rsp(op.reg.value);
}

bool writes_rsp(const ZydisDecodedInstruction& ins, const ZydisDecodedOperand* ops) noexcept {
    for (ZyanU8 i = 0; i < ins.operand_count_visible; ++i) {
        if (is_rsp_operand(ops[i]) &&
            (ops[i].actions & (ZYDIS_OPERAND_ACTION_WRITE | ZYDIS_OPERAND_ACTION_CONDWRITE)))
            return true;
    }
    return false;
}

bool is_hard_stack_break(ZydisMnemonic m) noexcept {
    switch (m) {
        case ZYDIS_MNEMONIC_RET:
        case ZYDIS_MNEMONIC_LEAVE:
        case ZYDIS_MNEMONIC_ENTER:
        case ZYDIS_MNEMONIC_INT:
        case ZYDIS_MNEMONIC_INT1:
        case ZYDIS_MNEMONIC_INT3:
        case ZYDIS_MNEMONIC_IRET:
        case ZYDIS_MNEMONIC_IRETD:
        case ZYDIS_MNEMONIC_IRETQ:
        case ZYDIS_MNEMONIC_SYSCALL:
        case ZYDIS_MNEMONIC_SYSRET:
        case ZYDIS_MNEMONIC_HLT:
            return true;
        default:
            return false;
    }
}

} // namespace

CaveBodyEffects analyze_cave_body(const uint8_t* body, size_t size,
                                  uintptr_t cave, uintptr_t continuation) {
    CaveBodyEffects effects;
    effects.writesFlags = false;
    if (!body || size == 0) {
        effects.reason = "the cave body is empty";
        return effects;
    }

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    int64_t rsp_delta = 0;
    bool saw_instruction = false;
    bool unsupported_rsp = false;
    ZydisMnemonic first_mnemonic = ZYDIS_MNEMONIC_INVALID;
    ZydisMnemonic before_final = ZYDIS_MNEMONIC_INVALID;
    size_t offset = 0;

    while (offset < size) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, body + offset, size - offset, &ins, ops))) {
            effects.reason = "the cave body has an undecodable instruction at +" +
                             std::to_string(offset);
            return effects;
        }
        saw_instruction = true;
        const auto mnemonic = static_cast<ZydisMnemonic>(ins.mnemonic);
        const bool final = offset + ins.length == size;

        if (is_hard_stack_break(mnemonic)) {
            effects.reason = "the cave body contains a return/leave/interrupt that would consume the caller's frame";
            return effects;
        }

        for (ZyanU8 i = 0; i < ins.operand_count_visible; ++i) {
            const auto& op = ops[i];
            if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP) {
                effects.hasRipRelative = true;
                if (effects.reason.empty())
                    effects.reason = "RIP-relative memory in the cave body would address the cave, not the original data";
            }
        }

        if (ins.meta.branch_type != ZYDIS_BRANCH_TYPE_NONE) {
            uintptr_t target = 0;
            const bool direct = ins.operand_count_visible > 0 &&
                                ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                                ops[0].imm.is_relative &&
                                ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[0], cave + offset, &target));
            if (mnemonic == ZYDIS_MNEMONIC_CALL) {
                effects.hasCall = true;
            } else if (!direct) {
                effects.reason = "the cave body has an indirect branch that cannot be proven to return";
                return effects;
            } else if (final) {
                if (mnemonic != ZYDIS_MNEMONIC_JMP || target != continuation) {
                    effects.reason = "the cave body must end with a direct jump to the exact continuation";
                    return effects;
                }
                effects.endsAtContinuation = true;
            } else {
                effects.hasBranch = true;
                const bool inside = target >= cave && target < cave + size;
                if (!inside && target != continuation) {
                    effects.branchesStayInside = false;
                    if (effects.reason.empty())
                        effects.reason = "an internal branch leaves the cave body";
                }
            }
        } else if (final) {
            effects.reason = "the cave body must end with a jump to the exact continuation";
            return effects;
        }

        if (mnemonic == ZYDIS_MNEMONIC_PUSH || mnemonic == ZYDIS_MNEMONIC_PUSHFQ ||
            mnemonic == ZYDIS_MNEMONIC_PUSHF) {
            rsp_delta -= 8;
        } else if (mnemonic == ZYDIS_MNEMONIC_POP || mnemonic == ZYDIS_MNEMONIC_POPFQ ||
                   mnemonic == ZYDIS_MNEMONIC_POPF) {
            rsp_delta += 8;
            if (ins.operand_count_visible > 0 && is_rsp_operand(ops[0]))
                unsupported_rsp = true;   // pop rsp takes its value from memory
        } else if (mnemonic == ZYDIS_MNEMONIC_SUB || mnemonic == ZYDIS_MNEMONIC_ADD) {
            if (ins.operand_count_visible >= 2 && is_rsp_operand(ops[0])) {
                if (ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && !ops[1].imm.is_relative) {
                    const int64_t amount = static_cast<int64_t>(ops[1].imm.value.u);
                    rsp_delta += (mnemonic == ZYDIS_MNEMONIC_SUB) ? -amount : amount;
                } else {
                    unsupported_rsp = true;
                }
            }
        } else if (mnemonic != ZYDIS_MNEMONIC_CALL && writes_rsp(ins, ops)) {
            unsupported_rsp = true;
        }

        if (mnemonic == ZYDIS_MNEMONIC_CALL ||
            (ins.meta.branch_type == ZYDIS_BRANCH_TYPE_NONE &&
             !mnemonic_is_flag_neutral(ins.mnemonic)))
            effects.writesFlags = true;
        if (std::getenv("HX_CAVE_DIAG"))
            std::fprintf(stderr, "[cave] +%zu mnemonic=%u len=%u branch=%d flags=%d\n",
                         offset, (unsigned)ins.mnemonic, (unsigned)ins.length,
                         (int)ins.meta.branch_type, effects.writesFlags ? 1 : 0);

        if (offset == 0) first_mnemonic = mnemonic;
        if (!final) before_final = mnemonic;
        offset += ins.length;
    }

    if (!saw_instruction) {
        effects.reason = "the cave body has no instructions";
        return effects;
    }
    if (!effects.endsAtContinuation) {
        if (effects.reason.empty())
            effects.reason = "the cave body does not end on the exact continuation";
        return effects;
    }
    if (first_mnemonic == ZYDIS_MNEMONIC_PUSHFQ &&
        before_final == ZYDIS_MNEMONIC_POPFQ) {
        effects.flagsPreserved = true;
        effects.writesFlags = false;
    }
    if (unsupported_rsp) {
        effects.reason = "the cave body writes RSP in a form that cannot be proven balanced";
        return effects;
    }
    effects.stackBalanced = rsp_delta == 0;
    if (!effects.stackBalanced) {
        effects.reason = "the cave body changes RSP by " + std::to_string(rsp_delta) +
                         " bytes before the continuation";
        return effects;
    }
    effects.decoded = true;
    if (!effects.hasRipRelative && effects.branchesStayInside)
        effects.reason.clear();
    return effects;
}

} // namespace hx
