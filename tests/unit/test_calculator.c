/* Exercise the calculator's input and arithmetic without a graphics server. */
#define main calculator_program_main
#include "../../user/bin/calculator.c"
#undef main

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)
int main(void) {
    press_clear();
    press_key_index(4); press_key_index(8); press_key_index(12);
    CHECK(current_value() == 741000);
    press_backspace(); CHECK(current_value() == 74000);
    press_clear(); press_digit(1); press_dot(); press_digit(2); press_digit(5);
    CHECK(current_value() == 1250);
    press_backspace(); CHECK(current_value() == 1200);
    press_digit(5); press_operator('*'); press_digit(2); press_equals();
    CHECK(!error && current_value() == 2500);
    press_clear(); press_digit(2); press_operator('+'); press_digit(3);
    press_operator('*'); press_digit(4); press_equals();
    CHECK(!error && current_value() == 20000);
    press_percent(); CHECK(current_value() == 200);
    press_clear(); press_digit(1); press_operator('/'); press_digit(0);
    press_equals(); CHECK(error);
    press_backspace(); CHECK(!error && current_value() == 0);
    return 0;
}
