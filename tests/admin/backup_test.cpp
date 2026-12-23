#include "admin/backup.h"

#include <gtest/gtest.h>

#include <functional>
#include <regex>
#include <sstream>

#include "admin/check.h"
#include "admin/offline_check.h"
#include "admin/session.h"
#include "admin/shell.h"
#include "executor/executor_test_util.h"
#include "storage/platform_test_util.h"

namespace krql {
namespace {

namespace fs = std::filesystem;

SimDisk::Bytes read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// 백업 폴더의 두 파일을 가상 디스크로 옮긴다.
std::unique_ptr<SimDisk> load_backup(const fs::path& directory) {
    auto disk = std::make_unique<SimDisk>();
    disk->create_data();
    disk->content(SimDisk::kData) = read_file(directory / "krql.db");
    disk->wal_store()->create_new();
    disk->wal_store()->publish_new();
    disk->content(SimDisk::kWal) = read_file(directory / "krql.wal");
    return disk;
}

struct Killed {};

// 모든 동작을 세고, 정한 동작에서 프로그램이 죽거나 디스크 오류가 난 것처럼 한다.
// 공개하기 전에 두 파일의 내용이 디스크에 남았는지도 확인한다.
class FaultyTarget final : public BackupTarget {
public:
    FaultyTarget(const fs::path& root, int fault_at, int error)
        : base_(root, "본"), fault_at_(fault_at), error_(error) {}

    int operations = 0;

    bool exists() override { return base_.exists(); }
    void prepare() override {
        step("준비");
        base_.prepare();
        step("준비 뒤");
    }
    std::unique_ptr<File> create_data() override {
        step("데이터 파일");
        return std::make_unique<Handle>(*this, base_.create_data());
    }
    std::unique_ptr<WalStore> wal_store() override {
        return std::make_unique<Store>(*this, base_.wal_store());
    }
    void publish() override {
        EXPECT_EQ(unsynced_, 0);
        EXPECT_EQ(open_, 0);
        EXPECT_TRUE(wal_published_);
        step("공개");
        base_.publish();
        if (error_ == 0) {
            step("공개 뒤");
        }
    }
    void discard() noexcept override { base_.discard(); }

private:
    bool fault() { return ++operations == fault_at_; }

    void step(const char* target) {
        if (fault()) {
            if (error_ == 0) {
                throw Killed{};
            }
            throw StorageError(StorageErrorCode::S006, target, "실패");
        }
    }

    class Handle final : public File {
    public:
        Handle(FaultyTarget& owner, std::unique_ptr<File> file)
            : owner_(&owner), file_(std::move(file)) {
            ++owner_->open_;
        }
        ~Handle() override {
            owner_->unsynced_ -= synced_ ? 0 : 1;
            --owner_->open_;
        }

        ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
            return file_->pread(buffer, size, offset);
        }
        ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override {
            if (owner_->fault()) {
                // 절반만 쓰인 채로 끊긴다.
                EXPECT_GE(file_->pwrite(buffer, size / 2, offset), 0);
                return stop();
            }
            owner_->unsynced_ += synced_ ? 1 : 0;
            synced_ = false;
            return file_->pwrite(buffer, size, offset);
        }
        int fsync() override {
            if (owner_->fault()) {
                return static_cast<int>(stop());
            }
            owner_->unsynced_ -= synced_ ? 0 : 1;
            synced_ = true;
            return file_->fsync();
        }
        int ftruncate(off_t size) override { return file_->ftruncate(size); }
        off_t size() override { return file_->size(); }

    private:
        ssize_t stop() {
            if (owner_->error_ == 0) {
                throw Killed{};
            }
            errno = owner_->error_;
            return -1;
        }

        FaultyTarget* owner_;
        std::unique_ptr<File> file_;
        bool synced_ = true;
    };

    class Store final : public WalStore {
    public:
        Store(FaultyTarget& owner, std::unique_ptr<WalStore> store)
            : owner_(&owner), store_(std::move(store)) {}
        std::unique_ptr<File> open() override { return store_->open(); }
        std::unique_ptr<File> create_new() override {
            owner_->step("WAL");
            return std::make_unique<Handle>(*owner_, store_->create_new());
        }
        void publish_new() override {
            EXPECT_EQ(owner_->unsynced_, 0);
            owner_->step("WAL 이름");
            store_->publish_new();
            owner_->wal_published_ = true;
        }
        void remove_new() override { store_->remove_new(); }

    private:
        FaultyTarget* owner_;
        std::unique_ptr<WalStore> store_;
    };

    DirectoryBackupTarget base_;
    int fault_at_;  // 0이면 끝까지 간다.
    int error_;     // 0이면 죽는다.
    int unsynced_ = 0;
    int open_ = 0;
    bool wal_published_ = false;
};

class BackupTest : public testing::Test {
protected:
    BackupTest() {
        db.run("테이블 [표]를 생성 ([번호] 정수 기본키, [글] 문자열(500));");
        db.run("[표]의 [글]에 인덱스 [색인]을 생성;");
        for (int i = 0; i < 12; ++i) {
            db.run("[표]에 (" + std::to_string(i) + ", '" + repeat("가", 300) + "')을 삽입;");
        }
    }

    BackupReport back_up_as(const std::string& name) {
        DirectoryBackupTarget target(root, name);
        return back_up(db.engine(), target);
    }

    void expect_error(ExecuteErrorCode code, const std::string& message,
                      const std::function<void()>& action) {
        try {
            action();
            ADD_FAILURE() << "오류가 나야 합니다: " << message;
        } catch (const ExecuteError& error) {
            EXPECT_EQ(error.code(), code) << error.what();
            EXPECT_NE(std::string(error.what()).find(message), std::string::npos) << error.what();
        }
    }

    void expect_complete(const fs::path& directory, const std::string& content) {
        ASSERT_TRUE(fs::exists(directory));
        auto disk = load_backup(directory);
        const OfflineCheck result =
            check_offline(*disk->open_data(), disk->wal_store()->open().get());
        ASSERT_TRUE(result.ok) << result.text;
        ASSERT_TRUE(result.text.starts_with("점검: "));  // 복구할 것이 없다.
        Database copy(std::move(disk), {Executor::kMinBufferPages, 1U << 20U});
        copy.open();
        ASSERT_EQ(copy.dump(), content);
        ASSERT_NO_FATAL_FAILURE(copy.check_consistency());
    }

    // .lock을 뺀 개수
    std::size_t entries() const {
        return static_cast<std::size_t>(
            std::count_if(fs::directory_iterator(root), fs::directory_iterator(),
                          [](const auto& entry) { return entry.path().filename() != ".lock"; }));
    }

    TempDirectory directory;
    fs::path root = directory.path() / "backup";
    Database db;
};

TEST_F(BackupTest, ContainsCommittedContentAtThatTime) {
    const std::string before = db.dump();
    const BackupReport report = back_up_as("하나");
    EXPECT_EQ(report.pages, db.pool().page_count());
    EXPECT_EQ(db.engine().wal().size(), 0U);
    EXPECT_TRUE(std::regex_match(describe(report),
                                 std::regex(std::to_string(report.pages) +
                                            "페이지, \\d+\\.\\dMB, \\d+\\.\\dms")));
    db.run("[표]에서 [번호] < 5인 행을 삭제;");
    back_up_as("둘");
    expect_complete(root / "하나", before);
    expect_complete(root / "둘", db.dump());
    EXPECT_EQ(entries(), 2U);
}

TEST_F(BackupTest, OnlyHeaderPageDiffersAndTailIsNotCopied) {
    db.engine().checkpoint(CheckpointReason::Close);
    auto source = db.disk().content(SimDisk::kData);
    db.disk().content(SimDisk::kData).resize(source.size() + 3 * kPageSize);  // 늘리다 만 흔적
    back_up_as("본");
    const auto copy = read_file(root / "본" / "krql.db");
    ASSERT_EQ(copy.size(), source.size());
    EXPECT_TRUE(std::equal(source.begin() + kPageSize, source.end(), copy.begin() + kPageSize));
    std::size_t different = 0;
    for (std::size_t i = 0; i < kPageSize; ++i) {
        different += source[i] != copy[i] ? 1U : 0U;
    }
    EXPECT_GT(different, 0U);
    EXPECT_LE(different, 12U);  // 체크섬과 database_id
}

// 백업본을 이어서 쓰고 강제로 끝내도 원본과 같이 복구된다.
TEST_F(BackupTest, BackupIsAWorkingDatabase) {
    back_up_as("본");
    Database copy(load_backup(root / "본"), {Executor::kMinBufferPages, 1U << 20U});
    copy.open();
    copy.run("[표]에 (100, '새 행')을 삽입;");
    copy.reopen();
    EXPECT_TRUE(copy.engine().recovery());
    EXPECT_EQ(copy.rows("[표]에서 모든 행을 조회;").size(), 13U);
    copy.check_consistency();
}

TEST_F(BackupTest, MixingFilesWithOriginalIsRejected) {
    back_up_as("본");
    db.run("[표]에 (100, '새 행')을 삽입;");
    for (const char* name : {SimDisk::kData, SimDisk::kWal}) {
        auto mixed = load_backup(root / "본");
        mixed->content(name) = db.disk().content(name);
        Database broken(std::move(mixed), {Executor::kMinBufferPages, 1U << 20U});
        expect_storage_error(StorageErrorCode::S011, [&] { broken.open(); });
    }
}

TEST_F(BackupTest, KilledAnywhereLeavesNothingOrCompleteBackup) {
    const std::string content = db.dump();
    int complete = 0;
    int point = 1;
    for (;; ++point) {
        fs::remove_all(root);
        try {
            FaultyTarget target(root, point, 0);
            back_up(db.engine(), target);
            break;
        } catch (const Killed&) {
        }
        const auto source = db.snapshot();
        if (fs::exists(root / "본")) {
            ++complete;
            ASSERT_NO_FATAL_FAILURE(expect_complete(root / "본", content)) << point;
        } else {
            // 만들다 만 것이 있어도 같은 이름으로 다시 백업할 수 있다.
            ASSERT_NO_THROW(back_up_as("본")) << point;
            ASSERT_NO_FATAL_FAILURE(expect_complete(root / "본", content)) << point;
        }
        ASSERT_EQ(entries(), 1U) << point;
        ASSERT_TRUE(db.snapshot() == source) << point;
    }
    EXPECT_EQ(complete, 1);  // 이름을 바꾼 뒤에 죽은 경우
    EXPECT_GT(point, static_cast<int>(db.pool().page_count()));
}

TEST_F(BackupTest, WriteFailureAnywhereIsE020AndLeavesNoFiles) {
    const std::string content = db.dump();
    for (int point = 1;; ++point) {
        FaultyTarget target(root, point, ENOSPC);
        bool finished = true;
        try {
            back_up(db.engine(), target);
        } catch (const ExecuteError& error) {
            finished = false;
            ASSERT_EQ(error.code(), ExecuteErrorCode::E020);
            ASSERT_TRUE(std::string(error.what()).starts_with("백업하지 못했습니다. "));
        }
        if (finished) {
            break;
        }
        // 준비하다 실패하면 지우지 않는다. 빈 임시 폴더는 다음 백업이 쓴다.
        if (point > 2) {
            ASSERT_EQ(entries(), 0U) << point;
        }
        ASSERT_EQ(db.dump(), content);
    }
    expect_complete(root / "본", content);
    db.run("[표]에 (100, '새 행')을 삽입;");
    db.close_and_reopen();
    db.check_consistency();
}

TEST_F(BackupTest, BrokenSourceIsE020AndSourceStaysUsable) {
    db.engine().checkpoint(CheckpointReason::Close);
    auto& content = db.disk().content(SimDisk::kData);
    const auto original = content;
    content[5 * kPageSize + 100] ^= 1;
    expect_error(ExecuteErrorCode::E020, "페이지 5: 체크섬이 맞지 않습니다",
                 [&] { back_up_as("본"); });
    EXPECT_EQ(entries(), 0U);

    // 체크섬은 맞지만 내용이 잘못된 원본은 복사본을 검사할 때 찾는다.
    content = original;
    Page header;
    std::copy_n(content.begin(), kPageSize, header.begin());
    set_header_catalog_root(header, kNoPage);
    update_checksum(header);
    std::copy(header.begin(), header.end(), content.begin());
    expect_error(ExecuteErrorCode::E020, "첫 문제: 페이지 0: 카탈로그가 없습니다",
                 [&] { back_up_as("본"); });
    EXPECT_EQ(entries(), 0U);

    content = original;
    content.resize(content.size() - 1);
    expect_error(ExecuteErrorCode::E020, "파일이 이 페이지 앞에서 끝납니다",
                 [&] { back_up_as("본"); });
    content = original;
    back_up_as("본");
    expect_complete(root / "본", db.dump());
}

TEST_F(BackupTest, ExistingBackupAndForeignFilesAreKept) {
    back_up_as("본");
    const auto first = read_file(root / "본" / "krql.db");
    expect_error(ExecuteErrorCode::E019, "이미 있습니다", [&] { back_up_as("본"); });
    EXPECT_TRUE(read_file(root / "본" / "krql.db") == first);
    std::ofstream(root / "파일") << "x";
    expect_error(ExecuteErrorCode::E019, "이미 있습니다", [&] { back_up_as("파일"); });
    std::error_code error;
    fs::create_symlink("없는곳", root / "연결", error);  // Windows에서는 권한이 필요하다.
    if (!error) {
        expect_error(ExecuteErrorCode::E019, "이미 있습니다", [&] { back_up_as("연결"); });
    }

    fs::create_directory(root / ".둘.tmp");
    std::ofstream(root / ".둘.tmp" / "krql.db") << "옛 내용";
    std::ofstream(root / ".둘.tmp" / "메모") << "x";
    expect_error(ExecuteErrorCode::E020, "지우지 않습니다 (메모)", [&] { back_up_as("둘"); });
    EXPECT_TRUE(fs::exists(root / ".둘.tmp" / "메모"));
    EXPECT_TRUE(fs::exists(root / ".둘.tmp" / "krql.db"));
    fs::remove(root / ".둘.tmp" / "메모");
    back_up_as("둘");
    expect_complete(root / "둘", db.dump());
}

// 다른 krql이 백업하는 동안에는 이름이 달라도 거부하고 그쪽의 파일을 건드리지 않는다.
TEST_F(BackupTest, SecondProcessIsRejected) {
    DirectoryBackupTarget first(root, "본");
    first.prepare();
    first.create_data();
    for (const char* name : {"본", "둘"}) {
        EXPECT_EQ(error_in_other_process([&] { DirectoryBackupTarget(root, name).prepare(); }),
                  StorageErrorCode::S009);
    }
    EXPECT_TRUE(fs::exists(root / ".본.tmp" / "krql.db"));
    EXPECT_FALSE(fs::exists(root / ".둘.tmp"));
}

TEST_F(BackupTest, UnusableRootIsE020) {
    std::ofstream(directory.path() / "backup") << "폴더가 아님";
    expect_error(ExecuteErrorCode::E020, "", [&] { back_up_as("본"); });
    EXPECT_EQ(fs::file_size(root), std::string("폴더가 아님").size());
}

TEST_F(BackupTest, Names) {
    const std::string longest = repeat("가", 33) + "a";
    ASSERT_EQ(longest.size(), 100U);
    for (const std::string& name : {std::string("a"), std::string("백업 1.old"), longest, std::string("COM0"),
          std::string("COM12"), std::string("NULL"), std::string("a.NUL")}) {
        EXPECT_NO_THROW(check_backup_name(name)) << name;
        back_up_as(name);
        EXPECT_TRUE(fs::exists(root / name / "krql.wal"));
    }
    for (const std::string& name :
         {std::string(), longest + "a", std::string("."), std::string(".."), std::string(".a"),
          std::string("a/b"), std::string("/a"), std::string("a\nb"), std::string("a\0b", 3), std::string("a."),
          std::string("a "), std::string("a\\b"), std::string("a:b"), std::string("a*"),
          std::string("a?"), std::string("a\""), std::string("<a"), std::string("a>"),
          std::string("a|b"), std::string("NUL"), std::string("con"), std::string("Aux.txt"),
          std::string("prn .x"), std::string("COM1"), std::string("lpt9.old")}) {
        expect_error(ExecuteErrorCode::E019, "백업 이름은", [&] { check_backup_name(name); });
    }
}

TEST_F(BackupTest, StatementAndLog) {
    std::ostringstream out;
    std::ostringstream err;
    Log log(directory.path() / "krql.log", err);
    log_engine(log, db.engine());
    Session session(db.engine(), db.executor(), &log, std::chrono::hours(1), root);
    std::istringstream in(
        "'본'으로 백업;\n시작;\n'둘'로 백업;\n취소;\n'본'으로 백업;\n'../a'로 백업;\n");
    EXPECT_EQ(run_interactive(session, in, out, err), kExitOk);
    EXPECT_TRUE(std::regex_search(
        out.str(), std::regex("백업 완료: .*/backup/본 \\(\\d+페이지, \\d+\\.\\dMB, \\d+\\.\\dms\\)\n")))
        << out.str();
    EXPECT_EQ(err.str(),
              "E017 1번째 문장: 트랜잭션 중에는 백업할 수 없습니다\n"
              "E019 1번째 문장: 같은 이름의 백업이 이미 있습니다\n"
              "E019 1번째 문장: 백업 이름은 1~100바이트이고, `.`으로 시작하거나 `.`과 빈칸으로 "
              "끝날 수 없습니다. 제어 문자와 / \\ : * ? \" < > |, NUL 같은 Windows 예약어도 쓸 수 "
              "없습니다\n");
    EXPECT_FALSE(fs::exists(root / "둘"));

    db.disk().content(SimDisk::kData)[5 * kPageSize + 100] ^= 1;
    EXPECT_EQ(run_batch(session, "'셋'으로 백업; 시작;", out, err), kExitStatementError);
    EXPECT_NE(err.str().find("E020 1번째 문장: 백업하지 못했습니다. 페이지 5: "), std::string::npos);
    EXPECT_FALSE(db.executor().in_transaction());

    const auto bytes = read_file(directory.path() / "krql.log");
    const std::string logged(bytes.begin(), bytes.end());
    EXPECT_NE(logged.find(" 정보 체크포인트(백업): "), std::string::npos);
    EXPECT_NE(logged.find(" 정보 백업 완료: "), std::string::npos);
    EXPECT_TRUE(std::regex_search(logged, std::regex(" 오류 .*/backup/셋: 백업하지 못했습니다. 페이지 5: ")));
    EXPECT_EQ(logged.find("이미 있습니다"), std::string::npos);
}

// 체크포인트 실패는 백업 실패가 아니라 저장소 오류다.
TEST_F(BackupTest, CheckpointFailureIsStorageError) {
    db.disk().fsync_error = EIO;
    expect_storage_error(StorageErrorCode::S006, [&] { back_up_as("본"); });
    EXPECT_FALSE(fs::exists(root));
}

}  // namespace
}  // namespace krql
