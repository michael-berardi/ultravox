#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int checks, failures, tests;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; fprintf(stderr, "FAIL %s:%d %s: ", __FILE__, __LINE__, #ok); fprintf(stderr, "" __VA_ARGS__); fputc('\n', stderr); } } while (0)
#define SAYS(err, want) CHECK(strstr((err).text, want), "got \"%s\"", (err).text)
#define TEST(name) do { tests++; name(); } while (0)
static inline int report(const char *suite) { printf("%s: %d tests, %d checks, %d failed\n", suite, tests, checks, failures); return failures != 0; }
