#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>
#include <iostream>
#include <streambuf>
#include <string>

#include "admin/terminal.h"

namespace krql {
namespace {

// 콘솔 입력을 UTF-16으로 읽어 UTF-8로 바꾼다. 바이트로 읽으면 한글이 깨지는 Windows가 있다.
class ConsoleInput final : public std::streambuf {
protected:
    int_type underflow() override {
        while (!ended_ && gptr() == egptr()) {
            read();
        }
        return gptr() == egptr() ? traits_type::eof() : traits_type::to_int_type(*gptr());
    }

private:
    static constexpr wchar_t kEndOfInput = 0x1A;  // Ctrl+Z

    static bool is_high_surrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }

    void read() {
        DWORD count = 0;
        ::SetLastError(ERROR_SUCCESS);
        if (::ReadConsoleW(::GetStdHandle(STD_INPUT_HANDLE), wide_.data() + kept_,
                           static_cast<DWORD>(wide_.size() - kept_), &count, nullptr) == 0) {
            ended_ = true;
            return;
        }
        if (count == 0) {
            // Ctrl+C로 끊긴 것은 입력의 끝이 아니다. 다시 읽는 동안 프로그램이 종료되고,
            // Ctrl+C를 무시하도록 실행했으면 이어서 입력받는다.
            ended_ = ::GetLastError() != ERROR_OPERATION_ABORTED;
            return;
        }
        if (at_line_start_ && wide_[0] == kEndOfInput) {
            ended_ = true;
            return;
        }
        std::size_t size = kept_ + count;
        at_line_start_ = wide_[size - 1] == L'\n';
        // 두 단위로 된 글자가 버퍼의 끝에서 나뉘면 다음에 이어 붙인다.
        const wchar_t last = wide_[size - 1];
        kept_ = is_high_surrogate(last) ? 1 : 0;
        size -= kept_;

        utf8_.resize(size * 3);
        const int written = ::WideCharToMultiByte(
            CP_UTF8, 0, wide_.data(), static_cast<int>(size), utf8_.data(),
            static_cast<int>(utf8_.size()), nullptr, nullptr);
        utf8_.resize(static_cast<std::size_t>(written));
        setg(utf8_.data(), utf8_.data(), utf8_.data() + utf8_.size());
        if (kept_ == 1) {
            wide_[0] = last;
        }
    }

    std::array<wchar_t, 8192> wide_{};
    std::size_t kept_ = 0;  // wide_ 앞에 남겨 둔 개수
    std::string utf8_;
    bool at_line_start_ = true;
    bool ended_ = false;
};

}  // namespace

bool input_is_terminal() {
    // _isatty는 NUL도 터미널로 본다.
    DWORD mode = 0;
    return ::GetConsoleMode(::GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
}

std::istream& terminal_input() {
    static ConsoleInput buffer;
    static std::istream stream(&buffer);
    return stream;
}

void wait_before_window_closes() {
    std::array<DWORD, 2> processes{};
    const DWORD count =
        ::GetConsoleProcessList(processes.data(), static_cast<DWORD>(processes.size()));
    if (count != 1 || !input_is_terminal()) {
        return;  // 다른 프로그램이 쓰는 터미널이다.
    }
    std::cerr << "Enter를 누르면 창을 닫습니다" << std::endl;
    std::string line;
    std::getline(terminal_input(), line);
}

}  // namespace krql
