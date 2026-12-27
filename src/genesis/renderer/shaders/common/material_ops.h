// Shared by the material graph compiler and the graph shader. No user-supplied
// instructions are deserialized. Recompile the node document on load.
#define GS_GRAPH_LIMIT 24
#define GS_OP_COLOR 1
#define GS_OP_BASE 2
#define GS_OP_EMISSION 3
#define GS_OP_U 4
#define GS_OP_V 5
#define GS_OP_TIME 6
#define GS_OP_RIM 7
#define GS_OP_NORMAL 8
#define GS_OP_POSITION 9
#define GS_OP_ROUGHNESS 10
#define GS_OP_METALLIC 11
#define GS_OP_ADD 12
#define GS_OP_SUB 13
#define GS_OP_MUL 14
#define GS_OP_DIV 15
#define GS_OP_MIX 16
#define GS_OP_SIN 17
#define GS_OP_ABS 18
#define GS_OP_FRACT 19
#define GS_OP_SATURATE 20
#define GS_OP_DOT 21
#define GS_OP_STEP 22
#define GS_OP_RED 23
#define GS_OP_GREEN 24
#define GS_OP_BLUE 25
