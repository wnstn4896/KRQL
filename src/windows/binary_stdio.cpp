// Windows에서만 모든 프로그램에 넣는다. 표준 입출력의 줄바꿈을 바꾸지 않게 한다.

#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <initializer_list>

namespace {

const bool binary_stdio = [] {
    bool ok = true;
    for (std::FILE* stream : {stdin, stdout, stderr}) {
        const int descriptor = ::_fileno(stream);
        // 연결된 곳이 없는 표준 입출력은 음수다.
        ok = (descriptor < 0 || ::_setmode(descriptor, _O_BINARY) != -1) && ok;
    }
    return ok;
}();

}  // namespace
