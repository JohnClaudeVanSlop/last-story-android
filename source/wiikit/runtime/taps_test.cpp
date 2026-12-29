// clang++ -std=c++20 taps_test.cpp && ./a.exe
#include "taps.h"
#include <cstdio>
#include <string>
static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("line %d: %s\n", __LINE__, #c); ++failed; } } while (0)
// one look every 33 ms; the changes before each, as "1" pressed "0" let go; what the looks see
static std::string seen(std::initializer_list<const char*> before, double start = 100) {
    Taps t; double at = start; t.look(at); std::string s;
    for (const char* c : before) { for (; *c; ++c) t.change(*c == '1' ? 4 : 0); s += t.look(at += 0.033) ? '1' : '0'; }
    return s;
}
int main() {
    CHECK(seen({"1", "", "", "0", ""}) == "11100");             // held: at once, and as long as it is
    CHECK(seen({"10", "", ""}) == "100");                       // a tap between two looks
    CHECK(seen({"1010", "", "", "", ""}) == "10100");           // two of them
    CHECK(seen({"101", "", "", ""}) == "1011");                 // a tap, then held
    CHECK(seen({"1", "01", "", "", "0", ""}) == "101100");      // let go and pressed again between two looks
    CHECK(seen({"1010101010", "", "", "", "", "", "", ""}).back() == '0');       // many: never left held
    CHECK(seen({"10101010101", "", "", "", "", "", "", ""}).back() == '1');
    Taps t; t.look(1); t.change(1); t.change(0); t.change(3);
    CHECK(t.look(3) == 3);                                      // nobody looked for two seconds: as it is now
    CHECK(t.look(3.03) == 3);
    t.change(2); CHECK(t.look(3.06) == 2);                      // each button by itself
    t.clear(); CHECK(t.look(3.09) == 0);
    std::puts(failed ? "taps: WRONG" : "taps: all right");
    return failed != 0;
}
