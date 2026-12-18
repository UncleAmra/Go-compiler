#ifndef MINIGO_OPT_H
#define MINIGO_OPT_H

#include <iostream>
#include "minigo/ssa.h"

namespace minigo {

/* Runs the -O1 passes on every function until nothing changes. With verbose,
 * prints the SSA before and after, and statistics, to log_out. */
void optimize_program(SSAProgram &prog, bool verbose = false, std::ostream &log_out = std::cout);

} // namespace minigo

#endif /* MINIGO_OPT_H */
