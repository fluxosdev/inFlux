#pragma once

/*
 * What compiler.c makes of a script, and run.c does: instructions that take values from a stack and
 * put others there. Each is a byte, followed by its operands. Here are the size of those and how
 * many values there are more on the stack after it. What is on the stack is written as a list,
 * whose last one is at the top.
 *
 * A "slot" is a parameter or variable of the function. Variables that functions inside of it use
 * are in boxes, and then the slot has the address of that.
 */
#define INSTRUCTIONS(X)                                                                          \
    X(UNDEFINED, 0, 1)                                                                           \
    X(NULL, 0, 1)                                                                                \
    X(TRUE, 0, 1)                                                                                \
    X(FALSE, 0, 1)                                                                               \
    X(EMPTY, 0, 1)                                                                               \
    X(SMALL, 1, 1)            /* a number from -128 to 127 */                                    \
    X(CONSTANT, 4, 1)                                                                            \
    X(POP, 0, -1)                                                                                \
    X(COPY, 0, 1)                                                                                \
    X(COPY_TWO, 0, 2)         /* a b -> a b a b */                                               \
    X(SWAP, 0, 0)                                                                                \
    X(SINK_TWO, 0, 0)         /* a b c -> c a b */                                               \
    X(SINK_THREE, 0, 0)       /* a b c d -> d a b c */                                           \
    X(THIS, 0, 1)                                                                                \
    X(NEW_TARGET, 0, 1)                                                                          \
    X(CALLEE, 0, 1)                                                                              \
    X(ARGUMENTS, 0, 1)                                                                           \
    X(REST, 2, 1)             /* an array of the arguments from this one on */                   \
                                                                                                 \
    X(GET_SLOT, 2, 1)                                                                            \
    X(PUT_SLOT, 2, -1)                                                                           \
    X(GET_BOX, 2, 1)                                                                             \
    X(PUT_BOX, 2, -1)                                                                            \
    X(GET_OUTER, 2, 1)        /* a variable of a function around this one */                     \
    X(PUT_OUTER, 2, -1)                                                                          \
    X(MAKE_BOX, 2, 0)         /* put the value of a slot into a new box */                       \
    X(RENEW_BOX, 2, 0)        /* the same, but for a value that is in a box already */           \
    X(CHECK, 4, 0)            /* fail if the value is JS_EMPTY */                                \
    X(FAIL_CONSTANT, 4, 0)                                                                       \
    X(GET_GLOBAL, 4, 1)                                                                          \
    X(FIND_GLOBAL, 4, 1)      /* undefined if it is not there */                                 \
    X(PUT_GLOBAL, 4, -1)                                                                         \
    X(DECLARE_VAR, 4, 0)                                                                         \
    X(DECLARE_LET, 4, 0)                                                                         \
    X(START_LET, 4, -1)       /* give it its first value */                                      \
    X(START_CONST, 4, -1)                                                                        \
    X(TO_OBJECT, 0, 0)        /* value -> object */                                              \
    X(FIND_WITH, 4, 1)        /* object -> object boolean: whether it has such a property */     \
                                                                                                 \
    X(GET_MEMBER, 4, 0)       /* object -> value */                                              \
    X(GET_METHOD, 4, 1)       /* object -> object value */                                       \
    X(PUT_MEMBER, 4, -1)      /* object value -> value */                                        \
    X(GET_ITEM, 0, -1)        /* object name -> value */                                         \
    X(GET_ITEM_METHOD, 0, 0)  /* object name -> object value */                                  \
    X(PUT_ITEM, 0, -2)        /* object name value -> value */                                   \
    X(GET_SUPER, 0, -1)       /* this name -> value */                                           \
    X(PUT_SUPER, 0, -2)       /* this name value -> value */                                     \
    X(DELETE, 0, -1)          /* object name -> boolean */                                       \
                                                                                                 \
    X(NEW_OBJECT, 0, 1)                                                                          \
    X(NEW_ARRAY, 0, 1)                                                                           \
    X(APPEND, 0, -1)          /* array value -> array */                                         \
    X(APPEND_HOLE, 0, 0)                                                                         \
    X(APPEND_ALL, 0, -1)      /* array iterable -> array */                                      \
    X(DEFINE, 4, -1)          /* object value -> object */                                       \
    X(DEFINE_ITEM, 0, -2)     /* object name value -> object */                                  \
    X(DEFINE_METHOD, 0, -2)   /* the same, but it is not seen in for-in */                       \
    X(DEFINE_ACCESSOR, 1, -2) /* the same. The operand is 1 for a setter, + 2 if it is seen */   \
    X(SET_PROTOTYPE, 0, -1)   /* object prototype -> object */                                   \
    X(SET_HOME, 0, 0)         /* object name method: it belongs there */                         \
    X(COPY_ALL, 0, -1)        /* object other -> object */                                       \
    X(COPY_REST, 0, -1)       /* object names -> all other properties */                         \
    X(CLASS, 1, 0)            /* parent constructor -> constructor prototype */                  \
    X(ADD_FIELD, 0, -2)       /* constructor prototype name function -> constructor prototype */ \
    X(START_FIELD, 0, -2)     /* constructor name function -> constructor */                     \
    X(CLOSURE, 4, 1)                                                                             \
    X(REGEXP, 8, 1)                                                                              \
                                                                                                 \
    /* The same order as in enum token. */                                                       \
    X(BIT_OR, 0, -1) X(BIT_XOR, 0, -1) X(BIT_AND, 0, -1)                                         \
    X(EQUAL, 0, -1) X(UNEQUAL, 0, -1) X(SAME, 0, -1) X(NOT_SAME, 0, -1)                          \
    X(LESS, 0, -1) X(GREATER, 0, -1) X(LESS_EQUAL, 0, -1) X(GREATER_EQUAL, 0, -1)                \
    X(INSTANCEOF, 0, -1) X(IN, 0, -1)                                                            \
    X(SHIFT_LEFT, 0, -1) X(SHIFT_RIGHT, 0, -1) X(SHIFT_UNSIGNED, 0, -1)                          \
    X(ADD, 0, -1) X(SUBTRACT, 0, -1) X(MULTIPLY, 0, -1) X(DIVIDE, 0, -1) X(MODULO, 0, -1)        \
    X(POWER, 0, -1)                                                                              \
    X(NOT, 0, 0) X(BIT_NOT, 0, 0) X(NEGATE, 0, 0) X(TO_NUMBER, 0, 0) X(TO_TEXT, 0, 0)            \
    X(TYPE_OF, 0, 0) X(INCREMENT, 0, 0) X(DECREMENT, 0, 0)                                       \
                                                                                                 \
    X(JUMP, 4, 0)                                                                                \
    X(LOOP, 4, 0)             /* the same, but backwards */                                      \
    X(JUMP_TRUE, 4, -1)                                                                          \
    X(JUMP_FALSE, 4, -1)                                                                         \
    /* These only take the value from the stack if they do not jump. */                          \
    X(KEEP_TRUE, 4, -1)                                                                          \
    X(KEEP_FALSE, 4, -1)                                                                         \
    X(KEEP_PRESENT, 4, -1)    /* neither undefined nor null */                                   \
    X(KEEP_DEFINED, 4, -1)                                                                       \
    X(JUMP_PRESENT, 4, 0)     /* this never takes it */                                          \
                                                                                                 \
    X(CALL, 2, 0)             /* this function arguments... -> value */                          \
    X(CALL_ALL, 0, -2)        /* this function array -> value */                                 \
    X(NEW, 2, 0)              /* the same, where `this` has no meaning */                        \
    X(NEW_ALL, 0, -2)                                                                            \
    X(SUPER, 2, 0)            /* new.target unused arguments... -> value */                      \
    X(SUPER_ALL, 0, -2)                                                                          \
    X(RETURN, 0, -1)                                                                             \
    X(CHOOSE_RESULT, 0, -1)   /* value this -> value, or `this` if that is undefined */          \
                                                                                                 \
    X(TRY, 4, 1)              /* -> marker. After an exception, it goes on there */              \
    X(TRY_FINALLY, 4, 1)      /* the same, also if a generator is left there for good */         \
    X(END_TRY, 0, -1)                                                                            \
    X(THROW, 0, -1)                                                                              \
    X(VISIT, 4, 0)            /* jump, and put there on the stack where to go on... */           \
    X(LEAVE, 0, -1)           /* ...after this */                                                \
                                                                                                 \
    X(START_IN, 0, 0)         /* object -> names */                                              \
    X(NEXT_IN, 4, 1)          /* names -> names name, or jump if there are no more */            \
    X(START_OF, 0, 2)         /* iterable -> iterator next marker */                             \
    X(NEXT_OF, 4, 1)          /* iterator next marker -> the same and a value, or jump */        \
    X(NEXT_WITH, 4, 0)        /* iterator next marker sent -> the same and a value, or jump with  \
                               * iterator next marker result */                                  \
    X(TAKE, 0, 1)             /* the same, but without more there is undefined */                \
    X(TAKE_ALL, 0, 1)         /* the same, as an array of all that are left */                   \
    X(END_OF, 0, -3)                                                                             \
                                                                                                 \
    X(START_GENERATOR, 0, 0)                                                                     \
    X(YIELD, 0, 0)            /* value -> what it is resumed with */                             \
    X(AWAIT, 0, 0)

enum instruction {
#define X(name, size, change) DO_##name,
    INSTRUCTIONS(X)
#undef X
    INSTRUCTION_COUNT,
};
