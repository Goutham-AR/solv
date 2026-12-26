#include "bytecode.h"
#include "memory.h"

void bytecode_init(ByteCode* bc) {
    bc->count    = 0;
    bc->capacity = 0;
    bc->code     = NULL;
    bc->lines    = NULL;
    value_array_init(&bc->constants);
}

void bytecode_free(Heap* heap, ByteCode* bc) {
    FREE_ARRAY(heap, uint8_t, bc->code,  bc->capacity);
    FREE_ARRAY(heap, int,     bc->lines, bc->capacity);
    value_array_free(heap, &bc->constants);
    bytecode_init(bc);
}

void bytecode_write_byte(Heap* heap, ByteCode* bc, u8 byte, int line) {
    if (bc->capacity < bc->count + 1) {
        int old      = bc->capacity;
        bc->capacity = GROW_CAPACITY(old);
        bc->code     = GROW_ARRAY(heap, uint8_t, bc->code,  old, bc->capacity);
        bc->lines    = GROW_ARRAY(heap, int,     bc->lines, old, bc->capacity);
    }
    bc->code[bc->count]  = byte;
    bc->lines[bc->count] = line;
    bc->count++;
}

void bytecode_write_opcode(Heap* heap, ByteCode* bc, OpCode code, int line) {
    bytecode_write_byte(heap, bc, to_u8(code), line);
}

int bytecode_add_constant(Heap* heap, ByteCode* bc, Value value) {
    return value_array_write(heap, &bc->constants, value);
}
