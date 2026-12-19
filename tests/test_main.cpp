#include <cstdio>

int run_cpu_tests();
int run_disc_tests();

int main() {
    const int failures = run_cpu_tests() + run_disc_tests();
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("all tests passed");
    return 0;
}
