#pragma once

#include <iosfwd>

namespace krql {

// 표준 입력이 파일이나 파이프가 아니라 사람이 입력하는 터미널인지
bool input_is_terminal();

// 터미널에서 입력한 글자를 UTF-8로 읽는 스트림. input_is_terminal()일 때만 쓴다.
std::istream& terminal_input();

// 프로그램이 끝나면 창이 사라지는 경우에만, 오류를 읽을 수 있게 Enter를 기다린다.
void wait_before_window_closes();

}  // namespace krql
