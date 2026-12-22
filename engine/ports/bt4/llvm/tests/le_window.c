/* WiiU-PORT-LAB: the address window (wpl-le -wpl-window). The program works at "game" addresses: a region mapped
   at 0x100000 (as the PS2's memory), pointers stored in it, integer casts, a constant address, function and data
   pointers in initialized tables, the C library returning pointers through memory (strtol). With the window the
   PPC build maps the region at wpl_window + 0x100000, yet must print what x86 prints at the real 0x100000. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct Node { struct Node *next; uint32_t value; const char *name; } Node;

static int twice(int x) { return 2 * x; }
static int square(int x) { return x * x; }
static int (*const kOps[2])(int) = {twice, square};
static const char kHello[] = "hello";
static struct { const char *text; int (*op)(int); void *none; } kEntry = {kHello, square, NULL};
static Node *gHead;

static int by_value(const void *a, const void *b)
{
    const Node *x = *(Node *const *)a, *y = *(Node *const *)b;
    return (int)x->value - (int)y->value;
}

int main(int argc, char **argv)
{
    if (argc > 2) { /* "w <file>" */
        FILE *f = fopen(argv[2], "wb");
        uint32_t v = 0x11223344;
        fwrite(&v, 4, 1, f); /* (written by x86: little-endian) */
        fclose(f);
        return 0;
    }
    uint8_t *region = mmap((void *)0x100000, 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (region == MAP_FAILED) {
        printf("mmap failed\n");
        return 1;
    }
    printf("region %#x\n", (unsigned)(uintptr_t)region);
    /* a list in the region, built through pointers kept in memory */
    Node *nodes = (Node *)(region + 0x100);
    static const char *names[4] = {"d", "b", "a", "c"};
    for (int i = 0; i < 4; i++) {
        nodes[i].value = (uint32_t)(40 - 10 * i) ^ 3;
        nodes[i].name = names[i];
        nodes[i].next = i < 3 ? &nodes[i + 1] : NULL;
    }
    gHead = nodes;
    for (Node *n = gHead; n; n = n->next)
        printf("node %#x value %u name %s next %#x\n", (unsigned)(uintptr_t)n, n->value, n->name, (unsigned)(uintptr_t)n->next);
    /* the region's raw words: game addresses, little-endian */
    printf("raw next of node 0: %02x %02x %02x %02x\n", region[0x100], region[0x101], region[0x102], region[0x103]);
    /* a constant address */
    *(volatile uint32_t *)0x100010 = 0xCAFE0001u;
    printf("const %08x\n", *(uint32_t *)(region + 0x10));
    /* integer round trip and arithmetic */
    uintptr_t a = (uintptr_t)&nodes[2];
    Node *back = (Node *)(a - sizeof(Node));
    printf("int %#x back %s diff %d\n", (unsigned)a, back->name, (int)(&nodes[3] - &nodes[0]));
    /* tables of function and data pointers */
    printf("ops %d %d entry %s %d none %d\n", kOps[0](7), kOps[1](7), kEntry.text, kEntry.op(5), kEntry.none == NULL);
    /* pointers sorted in the region */
    Node **order = (Node **)(region + 0x400);
    for (int i = 0; i < 4; i++)
        order[i] = &nodes[i];
    qsort(order, 4, sizeof *order, by_value);
    for (int i = 0; i < 4; i++)
        printf("sorted %s ", order[i]->name);
    printf("\n");
    /* the C library storing a pointer: strtol's end */
    char *s = (char *)region + 0x800, *end;
    strcpy(s, "123xyz");
    long v = strtol(s, &end, 10);
    char **slot = (char **)(region + 0x900);
    *slot = end;
    printf("strtol %ld end+%d rest %s\n", v, (int)(*slot - s), *slot);
    /* null kept null in memory */
    Node *nul = NULL;
    memcpy(region + 0xA00, &nul, sizeof nul);
    printf("null bytes %02x%02x%02x%02x\n", region[0xA00], region[0xA01], region[0xA02], region[0xA03]);
    /* a little-endian file value (so a build without the pass differs) */
    FILE *f = fopen(argv[1], "rb");
    uint32_t le = 0;
    fread(&le, 4, 1, f);
    fclose(f);
    printf("file %08x\n", le);
    return 0;
}
