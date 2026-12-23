#pragma once

#include "storage/page.h"

namespace krql {

// 버퍼 풀이 페이지의 변경을 넘기는 곳. 저장 모듈이 WAL의 형식을 알지 않아도 되게 한다.
class PageLog {
public:
    PageLog() = default;
    PageLog(const PageLog&) = delete;
    PageLog& operator=(const PageLog&) = delete;
    virtual ~PageLog() = default;

    // 앞선 실패로 멈춘 상태면 S006을 던진다.
    virtual void check_running() const = 0;

    // before에서 after로 바뀐 것을 기록하고, 페이지에 적을 LSN을 돌려준다.
    // 바뀐 것이 없으면 기록하지 않고 before의 LSN을 돌려준다.
    virtual Lsn log_change(PageId id, const Page& before, const Page& after) = 0;

    // lsn 앞의 기록이 모두 디스크에 남은 뒤에 돌아온다.
    virtual void make_durable(Lsn lsn) = 0;

    virtual Lsn end_lsn() const = 0;
};

}  // namespace krql
