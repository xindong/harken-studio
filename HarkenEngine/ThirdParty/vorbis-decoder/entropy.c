/* Compile the entropy stages together so clang-cl can inline their hot calls. */
#include "bitwise.c"
#include "codebook.c"
#include "res0.c"
#include "floor1.c"
