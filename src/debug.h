#ifndef SOLV_DEBUG_H
#define SOLV_DEBUG_H

#include "bytecode.h"
#include "object.h"

void debug_disassemble_function(ObjFunction* function);
int  debug_disassemble_instruction(ByteCode* bc, int offset);

#endif /* SOLV_DEBUG_H */
