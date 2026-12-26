# No start-up constant calls into another file

ANTS-1679, ANTS-1789.

C++ does not say in which order two source files build their file-scope
objects. A constant whose initialiser calls a function of another file can run
before that file's own constants exist.

## Contract

**INV-1.** No file-scope constant in `src/*.cpp` calls a namespace's function
in its initialiser. It is a function holding a `static` local instead, built at
its first use. Qt's own functions are exempt, and so is an inline function
that reads only `constexpr` data; the test names each of those.

Plain string lists and regular expressions stay as they are.

## Test

`test_static_init_order.cpp` (`test_claude`) scans the sources: the build
order decides whether the fault shows, so a run cannot prove it absent.
