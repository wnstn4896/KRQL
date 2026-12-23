#include <unistd.h>

#include "admin/terminal.h"

namespace krql {

bool input_is_terminal() {
    return ::isatty(STDIN_FILENO) == 1;
}

}  // namespace krql
