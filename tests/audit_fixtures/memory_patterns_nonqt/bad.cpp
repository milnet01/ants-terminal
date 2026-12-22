// Fixture for the memory_patterns call a non-Qt project gets: any allocation
// spelled with the keyword or the C heap functions. Comments avoid the literal
// tokens so they do not inflate the match count.
#include <cstdlib>

struct Widget { explicit Widget(int = 0) {} };

void owned_by_nobody(int n) {
    Widget *a = new Widget(n);              // @expect memory_patterns
    char *buf = (char *)malloc(128);        // @expect memory_patterns
    void *b2  = calloc(1, 128);             // @expect memory_patterns
    void *b3  = realloc(b2, 256);           // @expect memory_patterns
    (void)a; (void)buf; (void)b3;
}
