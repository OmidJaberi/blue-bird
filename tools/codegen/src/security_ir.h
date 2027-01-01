#ifndef BB_CODEGEN_SECURITY_IR_H
#define BB_CODEGEN_SECURITY_IR_H
#include "ir.h"

int bb_codegen_security_resolve(bb_codegen_project_t *project);
void bb_codegen_security_destroy(bb_codegen_ir_policy_t *policy);

#endif
