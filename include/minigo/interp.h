#ifndef MINIGO_INTERP_H
#define MINIGO_INTERP_H

#include "minigo/typecheck.h"

namespace minigo {

/* Runs a type-checked program directly on its abstract syntax tree (big-step
 * operational semantics, lecture 2). It prints what the compiled program would
 * print and returns the exit status the compiled program would return:
 * 0 normally, the argument of os.Exit, or 2 after a run-time panic. */
int interpret_program(const ASTProgram *prog);

} // namespace minigo

#endif /* MINIGO_INTERP_H */
