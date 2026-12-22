// Code the non-Qt memory_patterns pattern must not match. Heap functions are
// named here in UPPER-CASE (MALLOC, CALLOC, REALLOC).
#include <vector>

struct Widget {};

void by_value() {
    Widget w{};
    std::vector<Widget> renewed(4);
    int new_count = static_cast<int>(renewed.size());
    (void)w; (void)new_count;
}
