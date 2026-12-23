// Windows에서만 모든 프로그램에 넣는다. main보다 먼저 표준 입출력을 Linux와 같게 맞춘다.
// 줄바꿈을 바꾸지 않고, 실행하는 동안 콘솔이 출력을 UTF-8로 읽게 한다.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <cstdio>
#include <initializer_list>

namespace {

// 0이면 바꾸지 않았거나 콘솔이 없다.
UINT previous_code_page = 0;

void restore_code_page() {
    if (previous_code_page != 0) {
        ::SetConsoleOutputCP(previous_code_page);
    }
}

BOOL WINAPI restore_before_termination(DWORD) {
    restore_code_page();
    return FALSE;  // Ctrl+C 등은 원래대로 프로그램을 끝낸다.
}

class StandardStreams {
public:
    StandardStreams() {
        for (std::FILE* stream : {stdin, stdout, stderr}) {
            const int descriptor = ::_fileno(stream);
            if (descriptor >= 0) {  // 연결된 곳이 없으면 음수다.
                ::_setmode(descriptor, _O_BINARY);
            }
        }
        const UINT current = ::GetConsoleOutputCP();
        if (current != CP_UTF8 && ::SetConsoleOutputCP(CP_UTF8) != 0) {
            previous_code_page = current;
            ::SetConsoleCtrlHandler(restore_before_termination, TRUE);
        }
    }
    StandardStreams(const StandardStreams&) = delete;
    StandardStreams& operator=(const StandardStreams&) = delete;
    ~StandardStreams() { restore_code_page(); }
};

const StandardStreams standard_streams;

}  // namespace
