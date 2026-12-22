/* WiiU-PORT-LAB: C library calls that move non-byte data through memory (ports/bt4/platform/wpl_libc_le.c).
   With wpl-le, PPC must print what x86 prints. */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

typedef struct { int in; long out; } Job;

static void *work(void *p)
{
    Job *j = p;
    j->out = (long)j->in * 3;
    return p;
}

static void bytes(const char *name, const void *p, int n)
{
    const unsigned char *b = p;
    printf("%s:", name);
    for (int i = 0; i < n; i++)
        printf(" %02x", b[i]);
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc > 2) { /* "w <file>": write the data file */
        FILE *f = fopen(argv[2], "wb");
        fwrite("0123456789abc", 1, 13, f);
        fclose(f);
        return 0;
    }
    int x = 0x11223344;
    bytes("int", &x, 4);

    char *end;
    long v = strtol("123abc", &end, 10);
    double d = strtod("2.5e1xyz", &end);
    printf("strtol %ld strtod %g rest %s\n", v, d, end);
    unsigned long long u = strtoull("ffffffffff", &end, 16);
    printf("strtoull %llx rest '%s'\n", u, end);

    int a = 0, n = 0; short b = 0; unsigned char c = 0; long long ll = 0; float f = 0; double g = 0; char s[8] = "";
    int got = sscanf("7 -3 200 1234567890123 1.5 2.25 hi", "%d %hd %hhu %lld %f %lf %7s%n", &a, &b, &c, &ll, &f, &g, s, &n);
    printf("sscanf %d: %d %d %u %lld %g %g %s n=%d\n", got, a, b, c, ll, f, g, s, n);
    bytes("sscanf a", &a, 4);
    int skipped = 0;
    got = sscanf("9 10", "%*d %d", &skipped);
    printf("sscanf skip %d: %d\n", got, skipped);

    int e2;
    double m = frexp(48.0, &e2);
    printf("frexp %g %d\n", m, e2);

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("clock_gettime %s\n", ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000 ? "ok" : "BAD");
    time_t now = time(NULL), now2;
    time(&now2);
    printf("time %s\n", now > 1000000000 && now2 >= now && now2 - now < 5 ? "ok" : "BAD");

    time_t fixed = 1000000000;
    struct tm tm;
    gmtime_r(&fixed, &tm);
    printf("gmtime_r %d-%02d-%02d %02d:%02d:%02d wday %d\n", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday);
    struct tm *g2 = gmtime(&fixed);
    printf("gmtime yday %d\n", g2->tm_yday);

    struct stat st;
    int sr = stat(argv[1], &st);
    printf("stat %d size %lld reg %d\n", sr, (long long)st.st_size, S_ISREG(st.st_mode));

    errno = 0;
    FILE *nf = fopen("/nonexistent/wpl", "rb");
    printf("errno %s\n", nf == NULL && errno == ENOENT ? "ENOENT" : "BAD");
    fputs("stdout pointer ok\n", stdout);

    pthread_t t;
    Job j = {14, 0};
    void *ret = NULL;
    pthread_create(&t, NULL, work, &j);
    pthread_join(t, &ret);
    printf("thread %ld same %d\n", j.out, ret == &j);
    return 0;
}
