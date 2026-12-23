// 실제 콘솔(ConPTY)에서 krql을 실행하고, 사람이 하듯이 글자를 입력해 화면에 나온 것을 확인한다.

#define NTDDI_VERSION 0x0A000006
#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

constexpr auto kTimeout = std::chrono::seconds(10);

std::wstring wide(const std::string& text) {
    return std::filesystem::path(text).wstring();
}

class Console {
public:
    Console(const std::string& command, const std::filesystem::path& directory,
            bool ignore_interrupt = false) {
        HANDLE console_in = nullptr;
        HANDLE console_out = nullptr;
        check(::CreatePipe(&console_in, &input_, nullptr, 0));
        check(::CreatePipe(&output_, &console_out, nullptr, 0));
        check(::CreatePseudoConsole({200, 50}, console_in, console_out, 0, &console_) == S_OK);
        ::CloseHandle(console_in);
        ::CloseHandle(console_out);

        SIZE_T size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<std::uint8_t> attributes(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        check(::InitializeProcThreadAttributeList(list, 1, 0, &size));
        check(::UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console_,
                                          sizeof console_, nullptr, nullptr));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        // 테스트의 입출력이 파이프여도 자식은 콘솔을 쓰게 한다.
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.lpAttributeList = list;
        std::wstring line = wide(command);
        // Ctrl+C를 무시하는 설정은 자식에게 이어진다. 테스트를 실행한 셸의 설정을 지운다.
        check(::SetConsoleCtrlHandler(nullptr, ignore_interrupt ? TRUE : FALSE));
        check(::CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE,
                               EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(),
                               &startup.StartupInfo, &process_));
        ::DeleteProcThreadAttributeList(list);
        reader_ = std::thread([this] {
            char buffer[4096];
            DWORD count = 0;
            while (::ReadFile(output_, buffer, sizeof buffer, &count, nullptr) != 0 && count > 0) {
                const std::lock_guard lock(mutex_);
                screen_.append(buffer, count);
            }
        });
    }
    Console(const Console&) = delete;
    Console& operator=(const Console&) = delete;
    ~Console() {
        if (running()) {
            ::TerminateProcess(process_.hProcess, 99);
        }
        ::ClosePseudoConsole(console_);
        reader_.join();
        for (const HANDLE handle : {input_, output_, process_.hProcess, process_.hThread}) {
            ::CloseHandle(handle);
        }
    }

    void type(const std::string& text) {
        DWORD written = 0;
        check(::WriteFile(input_, text.data(), static_cast<DWORD>(text.size()), &written, nullptr));
        check(written == text.size());
    }

    // 앞에서 찾은 곳 뒤에 text가 나타날 때까지 기다린다. 콘솔은 줄 끝의 빈칸을 커서 이동으로
    // 바꾸기도 하므로 text를 빈칸으로 끝내지 않는다.
    void expect(const std::string& text) {
        const auto end = std::chrono::steady_clock::now() + kTimeout;
        while (std::chrono::steady_clock::now() < end) {
            {
                const std::lock_guard lock(mutex_);
                const std::string plain = without_escapes(screen_);
                const std::size_t found = plain.find(text, seen_);
                if (found != std::string::npos) {
                    seen_ = found + text.size();
                    return;
                }
            }
            ::Sleep(10);
        }
        const std::lock_guard lock(mutex_);
        const std::string plain = without_escapes(screen_);
        throw std::runtime_error("나오지 않음: " + text + "\n화면의 끝:\n" +
                                 plain.substr(plain.size() - std::min<std::size_t>(1000, plain.size())));
    }

    bool running() const { return ::WaitForSingleObject(process_.hProcess, 0) == WAIT_TIMEOUT; }

    DWORD exit_code() {
        EXPECT_EQ(::WaitForSingleObject(process_.hProcess, 20'000), WAIT_OBJECT_0);
        DWORD code = 0;
        ::GetExitCodeProcess(process_.hProcess, &code);
        return code;
    }

    std::string screen() {
        const std::lock_guard lock(mutex_);
        return without_escapes(screen_);
    }

private:
    static void check(bool ok) {
        if (!ok) {
            throw std::runtime_error("콘솔을 만들지 못했습니다: " +
                                     std::to_string(::GetLastError()));
        }
    }

    // 색과 커서 이동을 뺀 글자
    static std::string without_escapes(const std::string& text) {
        std::string result;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '\x1B') {
                result += text[i];
                continue;
            }
            if (++i < text.size() && text[i] == ']') {
                while (i < text.size() && text[i] != '\x07') {
                    ++i;
                }
            } else {
                while (++i < text.size() && (text[i] < '@' || text[i] > '~')) {
                }
            }
        }
        return result;
    }

    HANDLE input_ = nullptr;
    HANDLE output_ = nullptr;
    HPCON console_ = nullptr;
    PROCESS_INFORMATION process_{};
    std::thread reader_;
    std::mutex mutex_;
    std::string screen_;
    std::size_t seen_ = 0;
};

const std::string kKrql = "\"" KRQL_PROGRAM "\"";
const std::string kEnd = "\x1A\r";  // Ctrl+Z, Enter

TEST(Console, FirstRunCreatesAndAcceptsKorean) {
    const TempDirectory temp;
    {
        Console console(kKrql + " \"내 자료\"", temp.path());
        console.expect("내 자료에 데이터베이스가 없습니다. 만들까요? (예/아니오)");
        console.type("예\r");
        console.expect("데이터베이스 생성: 내 자료");
        console.expect("krql>");
        console.type("테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));\r");
        console.expect("\n테이블 [학생] 생성");
        console.type("[학생]에\r");
        console.expect("  ...");
        console.type("(1, '김하늘😀');[학생]에 (2, 'x')을 삽입;\r");  // 문법 오류
        console.expect("\nK");
        console.expect("krql>");
        console.type("[학생]에 (1, '김하늘😀')을 삽입;\r");
        console.expect("1행 삽입");
        console.type("[학생]에서 모든 행을 조회;\r");
        console.expect("\n1 | 김하늘😀");
        console.expect("(1행)");
        console.expect("krql>");
        console.type(kEnd);
        EXPECT_EQ(console.exit_code(), 0U);
    }
    // 화면에 보인 것이 아니라 저장된 바이트를 확인한다.
    std::ifstream file(temp.path() / "내 자료" / "krql.db", std::ios::binary);
    const std::string content(std::istreambuf_iterator<char>(file), {});
    EXPECT_NE(content.find("김하늘😀"), std::string::npos);
}

// 콘솔 버퍼(8192자)보다 긴 줄에서도 글자가 깨지지 않는다. 앞에 빈칸을 넣어, 두 단위로 된
// 글자가 버퍼의 끝에서 나뉘는 경우와 나뉘지 않는 경우를 모두 만든다.
TEST(Console, LongLineKeepsCharacters) {
    std::string emoji;
    for (int i = 0; i < 900; ++i) {
        emoji += "😀";
    }
    const std::vector<std::string> marks = {"가", "나나", "다다다", "라라라라", "마마마마마", "바"};
    for (const char* spaces : {"", " "}) {
        const TempDirectory temp;
        {
            Console console(kKrql, temp.path());
            console.expect("(예/아니오)");
            console.type("예\r");
            console.expect("krql>");
            console.type("테이블 [표]를 생성 ([글] 문자열(1000));\r");
            console.expect("\n테이블 [표] 생성");
            std::string statements = spaces;
            for (const auto& mark : marks) {
                statements += "[표]에 ('" + mark + emoji + "')을 삽입;";
            }
            console.type(statements + "\r");
            for (std::size_t i = 0; i < marks.size(); ++i) {
                console.expect("\n1행 삽입");
            }
            console.type(kEnd);
            EXPECT_EQ(console.exit_code(), 0U);
        }
        std::ifstream file(temp.path() / "data" / "krql.db", std::ios::binary);
        const std::string content(std::istreambuf_iterator<char>(file), {});
        for (const auto& mark : marks) {
            EXPECT_NE(content.find(mark + emoji), std::string::npos) << mark;
        }
    }
}

TEST(Console, RefusalAndErrorWaitForEnter) {
    const TempDirectory temp;
    {
        Console console(kKrql, temp.path());
        console.expect("(예/아니오)");
        console.type("아니오\r");
        console.expect("S006");
        console.expect("Enter를 누르면 창을 닫습니다");
        ::Sleep(200);
        EXPECT_TRUE(console.running());
        console.type("\r");
        EXPECT_EQ(console.exit_code(), 2U);
        EXPECT_FALSE(std::filesystem::exists(temp.path() / "data"));
    }
    // 데이터 파일만 잃은 폴더에는 묻지 않는다.
    std::filesystem::create_directory(temp.path() / "data");
    std::ofstream(temp.path() / "data" / "krql.wal") << "x";
    Console console(kKrql, temp.path());
    console.expect("S006");
    console.expect("Enter를 누르면");
    EXPECT_EQ(console.screen().find("만들까요"), std::string::npos);
    console.type("\r");
    EXPECT_EQ(console.exit_code(), 2U);
}

TEST(Console, SharedConsoleDoesNotWait) {
    const TempDirectory temp;
    Console console("cmd.exe /q /k", temp.path());
    console.expect(">");
    console.type(kKrql + " --unknown\r");
    console.expect("사용법:");
    console.type("echo 1%OS%2\r");  // 기다리고 있다면 krql이 이 줄을 읽는다.
    console.expect("1Windows_NT2");
    EXPECT_EQ(console.screen().find("Enter를"), std::string::npos);
}

// 아래 시험이 콘솔 안에서 실행한다. 코드 페이지가 949인 콘솔에서 krql을 실행한 뒤 값을 출력한다.
TEST(ConsoleHelper, DISABLED_PrintsCodePageAfterKrql) {
    ::SetConsoleCtrlHandler([](DWORD) -> BOOL { return TRUE; }, TRUE);  // 자식만 끝나게 한다.
    ASSERT_NE(::SetConsoleOutputCP(949), 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    std::wstring line = wide(kKrql);
    ASSERT_NE(::CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                               &startup, &process), 0);
    ::WaitForSingleObject(process.hProcess, INFINITE);
    const UINT code_page = ::GetConsoleOutputCP();
    ::SetConsoleOutputCP(CP_UTF8);
    std::cout << "code page " << code_page << std::endl;
}

TEST(Console, CodePageIsRestored) {
    wchar_t self[MAX_PATH];
    ASSERT_NE(::GetModuleFileNameW(nullptr, self, MAX_PATH), 0U);
    const std::string helper = "\"" + std::filesystem::path(self).string() +
                               "\" --gtest_also_run_disabled_tests --gtest_filter=ConsoleHelper.*";
    for (const std::string& end : {kEnd, std::string("\x03")}) {
        const TempDirectory temp;
        Console console(helper, temp.path());
        console.expect("(예/아니오)");
        console.type("예\r");
        console.expect("krql>");
        console.type(end);
        console.expect("code page 949");
    }
}

// Ctrl+C는 강제 종료다. 확정한 것만 남는다.
TEST(Console, InterruptKeepsOnlyCommittedChanges) {
    const TempDirectory temp;
    Console console("cmd.exe /q /k", temp.path());
    console.expect(">");
    console.type(kKrql + "\r");
    console.expect("(예/아니오)");
    console.type("예\r");
    console.expect("krql>");
    console.type("테이블 [표]를 생성 ([번호] 정수);[표]에 (1)을 삽입;시작;[표]에 (2)를 삽입;\r");
    console.expect("krql*>");
    console.type("\x03");
    console.expect(">");
    console.type(kKrql + "\r");
    console.expect("복구:");
    console.expect("krql>");
    console.type("[표]에서 모든 행을 조회;\r");
    console.expect("\n1");
    console.expect("(1행)");
}

TEST(Console, IgnoredInterruptContinues) {
    const TempDirectory temp;
    Console console(kKrql, temp.path(), true);
    console.expect("(예/아니오)");
    console.type("예\r");
    console.expect("krql>");
    console.type("\x03");
    ::Sleep(200);
    console.type("테이블 [표]를 생성 ([번호] 정수);\r");
    console.expect("\n테이블 [표] 생성");
    console.type(kEnd);
    EXPECT_EQ(console.exit_code(), 0U);
}

}  // namespace
}  // namespace krql
