#pragma once

#include <string>

#include "storage/file.h"

namespace krql {

struct OfflineCheck {
    bool ok = false;
    std::string text;  // 사용자에게 보여 줄 여러 줄
};

// krql이 열지 못하는 데이터베이스도 검사한다. 두 파일을 읽기만 하고, 복구는 메모리에서만 한다.
// wal이 없으면 nullptr를 준다. 읽지 못하거나 KRQL 데이터 파일이 아니면 S001, S002, S006을 던진다.
OfflineCheck check_offline(File& data, File* wal);

}  // namespace krql
