#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "test_suite.h"

#include <stdio.h>

int main(void)
{
    test_config_power_run();
    test_predictor_run();
    test_store_report_run();
    test_ready_run();

    if (test_failures) {
        fprintf(stderr, "%d test(s) failed\n", test_failures);
        return 1;
    }
    puts("all tests passed");
    return 0;
}
