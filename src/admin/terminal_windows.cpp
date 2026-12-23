#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "admin/terminal.h"

namespace krql {

bool input_is_terminal() {
    // _isatty는 NUL도 터미널로 본다.
    DWORD mode = 0;
    return ::GetConsoleMode(::GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
}

}  // namespace krql
