/* opcodes.h - the VM's instructions, as X(name).
 *
 * An instruction is one 32-bit word: the opcode in the low 8 bits and an
 * operand A in the upper 24. Some are followed by extra words (W1, W2). */
#define OPCODES(X)                                                             \
    X(CONST)          /* push consts[A] */                                     \
    X(NONE)                                                                    \
    X(YES)                                                                     \
    X(NO)                                                                      \
    X(INT)            /* push A - 2^23 */                                      \
    X(POP)                                                                     \
    X(DUP)                                                                     \
    X(DUP2)           /* a b -> a b a b */                                     \
    X(SWAP)                                                                    \
    X(TUCK)           /* a b -> b a b */                                       \
    X(ROT)            /* v a b -> a b v */                                     \
    X(GET_LOCAL)                                                               \
    X(SET_LOCAL)                                                               \
    X(GET_UP)                                                                  \
    X(SET_UP)                                                                  \
    X(GET_GLOBAL)                                                              \
    X(SET_GLOBAL)                                                              \
    X(GET_BUILTIN)                                                             \
    X(GET_ATTR)       /* name consts[A]; W1 cache */                           \
    X(SET_ATTR)       /* object value; name consts[A]; W1 cache */             \
    X(GET_INDEX)                                                               \
    X(SET_INDEX)                                                               \
    X(ADD)                                                                     \
    X(SUB)                                                                     \
    X(MUL)                                                                     \
    X(DIV)                                                                     \
    X(FLOORDIV)                                                                \
    X(MOD)                                                                     \
    X(POW)                                                                     \
    X(ADD_INT)        /* add A - 2^23 */                                       \
    X(SUB_INT)                                                                 \
    X(NEG)                                                                     \
    X(NOT)                                                                     \
    X(EQ)                                                                      \
    X(NE)                                                                      \
    X(LT)                                                                      \
    X(LE)                                                                      \
    X(GT)                                                                      \
    X(GE)                                                                      \
    X(IN)                                                                      \
    X(NOT_IN)                                                                  \
    X(IS)                                                                      \
    X(IS_NOT)                                                                  \
    X(JUMP)                                                                    \
    X(LOOP)           /* a backwards jump, where collection may happen */      \
    X(JUMP_IF_NO)     /* pops */                                               \
    X(JUMP_NOT_EQ)    /* compare and jump in one step; same order as EQ... */  \
    X(JUMP_NOT_NE)                                                             \
    X(JUMP_NOT_LT)                                                             \
    X(JUMP_NOT_LE)                                                             \
    X(JUMP_NOT_GT)                                                             \
    X(JUMP_NOT_GE)                                                             \
    X(JUMP_NO_KEEP)   /* jumps keeping the value, else pops it */              \
    X(JUMP_YES_KEEP)                                                           \
    X(JUMP_IF_SET)    /* local A has a value; W1 target */                     \
    X(CALL)           /* A values */                                           \
    X(CALL_EX)        /* function list map */                                  \
    X(INVOKE)         /* name consts[A]; W1 count; W2 cache */                 \
    X(SUPER)          /* name consts[A]; W1 count */                           \
    X(GET_SUPER)      /* self -> bound method */                               \
    X(RETURN)                                                                  \
    X(LIST)           /* A items */                                            \
    X(LIST_MORE)      /* list, then A items */                                 \
    X(LIST_SPREAD)    /* list, then a value to add all of */                   \
    X(MAP)            /* A pairs */                                            \
    X(MAP_MORE)                                                                \
    X(NAMED)          /* map value -> map; name consts[A], refuses repeats */  \
    X(RANGE)          /* A = 1 when there is a `by` */                         \
    X(INTERP)         /* joins A values into text */                           \
    X(APPEND)         /* list value -> */                                      \
    X(UNPACK)         /* list -> its A items, the first on top */              \
    X(CLOSURE)        /* consts[A]; one word per upvalue */                    \
    X(CLASS)          /* parent -> class; name consts[A]; W1 record */         \
    X(METHOD)         /* class fn -> class; name consts[A] */                  \
    X(FIELDS)         /* class fn -> class */                                  \
    X(CHECK_CLASS)    /* for `extend` */                                       \
    X(SAY)            /* A values */                                           \
    X(FAIL)                                                                    \
    X(TRY)            /* handler at A */                                       \
    X(POP_TRY)                                                                 \
    X(FOR_PREP)       /* locals A, A+1, A+2 hold the loop's state */           \
    X(FOR_NEXT)       /* W1 exit */                                            \
    X(FOR_NEXT2)      /* W1 exit; pushes position or key, then item */         \
    X(REPEAT_PREP)                                                             \
    X(REPEAT_NEXT)    /* W1 exit */                                            \
    X(USE)

typedef enum {
#define X(name) OP_##name,
    OPCODES(X)
#undef X
} OpCode;

#define INT_BIAS (1 << 23)
