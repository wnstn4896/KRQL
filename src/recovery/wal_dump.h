#pragma once

#include <iosfwd>

#include "storage/file.h"

namespace krql {

// WAL의 레코드를 사람이 읽을 수 있게 한 줄씩 쓴다. show_bytes면 바뀐 바이트도 쓴다.
// 끝까지 올바르면 true, 중간에 끊겨 있으면 false를 돌려준다.
bool dump_wal(File& file, std::ostream& out, bool show_bytes);

}  // namespace krql
