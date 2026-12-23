#include <unistd.h>

#include <iostream>

#include "admin/terminal.h"

namespace krql {

bool input_is_terminal() {
    return ::isatty(STDIN_FILENO) == 1;
}

std::istream& terminal_input() {
    return std::cin;
}

void wait_before_window_closes() {}  // 터미널이 프로그램과 함께 닫히지 않는다.

}  // namespace krql
