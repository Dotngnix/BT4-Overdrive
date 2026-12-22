/* WiiU-PORT-LAB: -wpl-window with declarations that disagree with the definition (pointer against int), as in the
   BT4 decomp (eft_g.c `extern void *EftShot_GetCharPack(...)` for eft_h.c `s32 EftShot_GetCharPack(...)`).
   Two units: this file without and with WPL_PART_B (test-le.sh: WPL_TWO_UNITS). With the window and -wpl-protos the
   PPC build must print what x86 prints. */
/* WPL_TWO_UNITS */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Node { struct Node *next; uint32_t value; } Node;

#ifndef WPL_PART_B
/* the definitions: integers hold addresses */
Node gNodes[2];
int a_get(int i) { return (int)&gNodes[i]; }
void *a_echo(void *p) { return p; }
int a_deref(int p) { return (int)((Node *)p)->value; }
void a_link(int from, Node *to) { ((Node *)from)->next = to; }
/* a task callback that takes an index where its class says pointer (the decomp's EftChar_Init) */
int gSeen[4];
void a_init(Node *task, int i) { gSeen[i & 3] += 1 + (task == &gNodes[1]); }
/* defined with fixed parameters, declared variadic by its caller (the decomp's sceSdRemote) */
int a_remote(int cmd, int n, Node *node) { return cmd == 1 ? (int)node->value * n : 0; }
/* two functions local to their files with one name and different parameters (the decomp's two `static start`) */
static __attribute__((noinline)) int pick(Node *n, const Node *m) { return (int)(n->value + 10 * m->value); }
int a_pick(void) { return pick(&gNodes[0], &gNodes[1]); }
/* a program function that native code calls back (qsort): host pointers */
int a_cmp(const void *x, const void *y) { return (*(const Node *const *)x)->value - (*(const Node *const *)y)->value; }
#else
/* the declarations another file uses */
extern void *a_get(int i);
extern int a_echo(int p);
extern int a_deref(void *p);
extern void a_link(Node *from, int to);
extern Node gNodes[2];
extern int gSeen[4];
extern void a_init(Node *task, int i);
extern int a_cmp(const void *x, const void *y);
extern int a_remote(int cmd, ...); /* defined with fixed parameters (the decomp's sceSdRemote) */
extern int a_pick(void);
static __attribute__((noinline)) int pick(void) { return a_pick(); }
typedef void (*InitFn)(Node *task, void *arg);
static InitFn kInit = (InitFn)a_init;

int main(void)
{
    Node *n0 = a_get(0), *n1 = a_get(1);
    unsigned char b[4];
    uint32_t v = 0x11223344;
    n0->value = 7;
    n1->value = 9;
    printf("get: %d %d\n", n0 == &gNodes[0], n1 == &gNodes[1]);
    printf("echo: %d\n", a_echo((int)n1) == (int)n1);
    printf("deref: %d %d\n", a_deref(n0), a_deref(n1));
    a_link(n0, (int)n1);
    printf("link: %d %u\n", gNodes[0].next == &gNodes[1], gNodes[0].next->value);
    printf("null: %d\n", a_get(0) != 0 && a_echo(0) == 0);
    {
        int i;
        Node *order[2] = {n1, n0};
        for (i = 0; i < 3; i++)
            kInit(n1, (void *)i);
        printf("callback: %d %d %d %d\n", gSeen[0], gSeen[1], gSeen[2], gSeen[3]);
        printf("variadic: %d\n", a_remote(1, 3, n1));
        printf("local: %d\n", pick());
        qsort(order, 2, sizeof(order[0]), a_cmp);
        printf("qsort: %u %u\n", order[0]->value, order[1]->value);
    }
    memcpy(b, &v, 4);
    printf("bytes: %02x %02x %02x %02x\n", b[0], b[1], b[2], b[3]);
    return 0;
}
#endif
