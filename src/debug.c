#include "debug.h"
#include "value.h"
#include <stdio.h>

static int simple_instr(const char* name, int offset) {
    printf("%s\n", name);
    return offset + 1;
}

static int constant_instr(const char* name, ByteCode* bc, int offset) {
    u8    idx      = bc->code[offset + 1];
    Value constant = bc->constants.values[idx];
    printf("%s %d [", name, idx);
    value_print(stdout, constant);
    printf("]\n");
    return offset + 2;
}

static int byte_instr(const char* name, ByteCode* bc, int offset) {
    printf("%s %d\n", name, bc->code[offset + 1]);
    return offset + 2;
}

static int jump_instr(const char* name, int sign, ByteCode* bc, int offset) {
    u16 jump = (u16)((bc->code[offset + 1] << 8) | bc->code[offset + 2]);
    printf("%s %d -> %d\n", name, offset, offset + 3 + sign * (int)jump);
    return offset + 3;
}

static int closure_instr(ByteCode* bc, int offset) {
    ObjFunction* function = AS_FUNCTION(bc->constants.values[bc->code[offset + 1]]);
    offset = constant_instr("Closure", bc, offset);
    for (int i = 0; i < function->upvalue_count; i++, offset += 2) {
        printf("          %04d   upvalue %d is %s %d\n", offset, i,
               bc->code[offset] ? "local" : "upvalue", bc->code[offset + 1]);
    }
    return offset;
}

void debug_disassemble_function(ObjFunction* function) {
    ByteCode* bc = &function->bytecode;
    printf("== disassembly ");
    value_print(stdout, OBJ_VAL(function));
    printf(" ==\n");
    for (int offset = 0; offset < bc->count; )
        offset = debug_disassemble_instruction(bc, offset);
}

int debug_disassemble_instruction(ByteCode* bc, int offset) {
    printf("%03d %04d ", bc->lines[offset], offset);
    OpCode instr = (OpCode)bc->code[offset];
    switch (instr) {
    case OP_RETURN:        return simple_instr("Return",        offset);
    case OP_CONSTANT:      return constant_instr("Constant",    bc, offset);
    case OP_NEGATE:        return simple_instr("Negate",        offset);
    case OP_ADD:           return simple_instr("Add",           offset);
    case OP_SUBTRACT:      return simple_instr("Subtract",      offset);
    case OP_MULTIPLY:      return simple_instr("Multiply",      offset);
    case OP_DIVIDE:        return simple_instr("Divide",        offset);
    case OP_NIL:           return simple_instr("Nil",           offset);
    case OP_TRUE:          return simple_instr("True",          offset);
    case OP_FALSE:         return simple_instr("False",         offset);
    case OP_NOT:           return simple_instr("Not",           offset);
    case OP_EQUAL:         return simple_instr("Equal",         offset);
    case OP_GREATER:       return simple_instr("Greater",       offset);
    case OP_LESS:          return simple_instr("Less",          offset);
    case OP_POP:           return simple_instr("Pop",           offset);
    case OP_DUP:           return simple_instr("Dup",           offset);
    case OP_SLIDE:         return byte_instr("Slide",           bc, offset);
    case OP_DEFINE_GLOBAL: return constant_instr("DefineGlobal",bc, offset);
    case OP_GET_GLOBAL:    return constant_instr("GetGlobal",   bc, offset);
    case OP_SET_GLOBAL:    return constant_instr("SetGlobal",   bc, offset);
    case OP_GET_LOCAL:     return byte_instr("GetLocal",        bc, offset);
    case OP_SET_LOCAL:     return byte_instr("SetLocal",        bc, offset);
    case OP_GET_UPVALUE:   return byte_instr("GetUpvalue",      bc, offset);
    case OP_SET_UPVALUE:   return byte_instr("SetUpvalue",      bc, offset);
    case OP_CLOSE_UPVALUES:return byte_instr("CloseUpvalues",   bc, offset);
    case OP_CLOSURE:       return closure_instr(bc, offset);
    case OP_LIST:          return simple_instr("List",          offset);
    case OP_LIST_ADD:      return simple_instr("ListAdd",       offset);
    case OP_MAP:           return simple_instr("Map",           offset);
    case OP_MAP_ADD:       return simple_instr("MapAdd",        offset);
    case OP_GET_INDEX:     return simple_instr("GetIndex",      offset);
    case OP_SET_INDEX:     return simple_instr("SetIndex",      offset);
    case OP_FOR_NEXT:      return jump_instr("ForNext",       1, bc, offset);
    case OP_JMP:           return jump_instr("Jmp",           1, bc, offset);
    case OP_JMP_IF_FALSE:  return jump_instr("JmpIfFalse",    1, bc, offset);
    case OP_LOOP:          return jump_instr("Loop",         -1, bc, offset);
    case OP_CALL:          return byte_instr("Call",            bc, offset);
    case OP_IN_RANGE:      return byte_instr("InRange",         bc, offset);
    case OP_NO_MATCH:      return simple_instr("NoMatch",       offset);
    case OP_NEEDS:         return constant_instr("Needs",       bc, offset);
    default:
        printf("unknown opcode %d\n", (int)instr);
        return offset + 1;
    }
}
