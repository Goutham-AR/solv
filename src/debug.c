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

static int field_instr(const char* name, ByteCode* bc, int offset) {
    int next = constant_instr(name, bc, offset);
    printf("          %04d   operand %d\n", next, bc->code[next]);
    return next + 1;
}

static int variant_value_instr(ByteCode* bc, int offset) {
    printf("VariantValue %d operand %d\n", bc->code[offset + 1], bc->code[offset + 2]);
    return offset + 3;
}

static int default_instr(ByteCode* bc, int offset) {
    int next = constant_instr("Default", bc, offset);
    u16 jump = (u16)((bc->code[next] << 8) | bc->code[next + 1]);
    printf("          %04d   -> %d\n", next, next + 2 + jump);
    return next + 2;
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
    case OP_STRUCT:        return constant_instr("Struct",      bc, offset);
    case OP_FIELD:         return field_instr("Field",          bc, offset);
    case OP_METHOD:        return constant_instr("Method",      bc, offset);
    case OP_ENUM:          return constant_instr("Enum",        bc, offset);
    case OP_VARIANT:       return field_instr("Variant",        bc, offset);
    case OP_NEW:           return simple_instr("New",           offset);
    case OP_INIT_FIELD:    return constant_instr("InitField",   bc, offset);
    case OP_DEFAULT:       return default_instr(bc, offset);
    case OP_NEW_DONE:      return simple_instr("NewDone",       offset);
    case OP_GET_FIELD:     return constant_instr("GetField",    bc, offset);
    case OP_SET_FIELD:     return constant_instr("SetField",    bc, offset);
    case OP_INVOKE:        return field_instr("Invoke",         bc, offset);
    case OP_JMP:           return jump_instr("Jmp",           1, bc, offset);
    case OP_JMP_IF_FALSE:  return jump_instr("JmpIfFalse",    1, bc, offset);
    case OP_LOOP:          return jump_instr("Loop",         -1, bc, offset);
    case OP_CALL:          return byte_instr("Call",            bc, offset);
    case OP_IN_RANGE:      return byte_instr("InRange",         bc, offset);
    case OP_IS_VARIANT:    return field_instr("IsVariant",      bc, offset);
    case OP_VARIANT_VALUE: return variant_value_instr(bc, offset);
    case OP_NO_MATCH:      return simple_instr("NoMatch",       offset);
    case OP_NEEDS:         return constant_instr("Needs",       bc, offset);
    case OP_IS_SIMPLE:     return byte_instr("IsSimple",        bc, offset);
    case OP_IS_OF_TYPE:    return simple_instr("IsOfType",      offset);
    default:
        printf("unknown opcode %d\n", (int)instr);
        return offset + 1;
    }
}
