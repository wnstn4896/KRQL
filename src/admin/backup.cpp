#include "admin/backup.h"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <system_error>
#include <utility>

#include "admin/check.h"
#include "admin/format.h"
#include "executor/execute_error.h"
#include "recovery/wal.h"
#include "storage/page.h"
#include "storage/platform.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr std::size_t kMaxNameBytes = 100;
// 만들다 만 백업에 있을 수 있는 파일
constexpr const char* kFileNames[] = {"krql.db", "krql.wal", "krql.wal.new"};

[[noreturn]] void throw_failed(const std::filesystem::path& path, const std::string& action,
                               const std::error_code& error) {
    throw StorageError(StorageErrorCode::S006, path.string(), action + ": " + error.message());
}

// Windows가 장치 이름으로 쓰는지. 확장자와 대소문자는 상관없다.
bool is_reserved_on_windows(const std::string& name) {
    std::string stem = name.substr(0, name.find('.'));
    stem.erase(stem.find_last_not_of(' ') + 1);
    std::transform(stem.begin(), stem.end(), stem.begin(),
                   [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
    if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT"))) {
        return stem[3] >= '1' && stem[3] <= '9';
    }
    return stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL";
}

void copy_pages(File& source, File& copy, std::uint32_t pages, std::uint64_t database_id) {
    Page page{};
    for (PageId id = 0; id < pages; ++id) {
        const auto offset = static_cast<off_t>(id) * static_cast<off_t>(kPageSize);
        if (read_up_to(source, page, offset, page_name(id)) < kPageSize) {
            throw StorageError(StorageErrorCode::S005, page_name(id),
                               "파일이 이 페이지 앞에서 끝납니다");
        }
        verify_page(page, id);
        if (id == kHeaderPageId) {
            set_header_database_id(page, database_id);
            update_checksum(page);
        }
        write_all(copy, page, offset, "복사본의 " + page_name(id));
    }
}

void write_backup(StorageEngine& engine, BackupTarget& target, std::uint32_t pages) {
    const std::uint64_t id = new_database_id();
    const Lsn lsn = engine.wal().end_lsn();
    auto data = target.create_data();
    copy_pages(*engine.pool().read_only_file(), *data, pages, id);
    sync_file(*data, "복사본");
    // WAL의 이름을 디스크에 남길 때 데이터 파일의 이름도 함께 남는다.
    Wal::create(target.wal_store(), {lsn, id});

    const CheckReport report = check_database(*data, lsn);
    if (!report.ok()) {
        throw StorageError(StorageErrorCode::S010, "복사본",
                           "점검에서 문제 " + std::to_string(report.problem_count) +
                               "개를 찾았습니다. 첫 문제: " + report.problems.front());
    }
    data.reset();  // Windows에서는 안의 파일이 열린 폴더의 이름을 바꿀 수 없다.
    target.publish();
}

}  // namespace

DirectoryBackupTarget::DirectoryBackupTarget(std::filesystem::path root, const std::string& name)
    : root_(std::move(root)), final_(root_ / name), temporary_(root_ / ("." + name + ".tmp")) {}

bool DirectoryBackupTarget::exists() {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(final_, error);
    if (status.type() == std::filesystem::file_type::none) {
        throw_failed(final_, "확인하지 못했습니다", error);
    }
    return status.type() != std::filesystem::file_type::not_found;
}

void DirectoryBackupTarget::prepare() {
    std::error_code error;
    if (std::filesystem::create_directory(root_, error)) {
        const auto parent = std::filesystem::absolute(root_).lexically_normal().parent_path();
        sync_directory(parent);
    } else if (error) {
        throw_failed(root_, "폴더를 만들지 못했습니다", error);
    }
    // 같은 곳에 백업하는 다른 krql이 같은 임시 폴더를 쓰지 못하게 한다.
    lock_ = open_file(root_ / ".lock", OpenMode::CreateOrOpen, FileLock::Exclusive);
    if (std::filesystem::create_directory(temporary_, error)) {
        return;
    }
    if (error) {
        throw_failed(temporary_, "폴더를 만들지 못했습니다", error);
    }

    // 이전에 만들다 만 백업이다. 우리가 만든 파일만 있을 때에만 지운다.
    std::filesystem::directory_iterator entry(temporary_, error);
    for (; !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        const std::string name = entry->path().filename().string();
        if (std::find(std::begin(kFileNames), std::end(kFileNames), name) ==
            std::end(kFileNames)) {
            throw StorageError(StorageErrorCode::S006, temporary_.string(),
                               "백업이 만들지 않은 파일이 있어 지우지 않습니다 (" + name + ")");
        }
    }
    if (error) {
        throw_failed(temporary_, "폴더를 읽지 못했습니다", error);
    }
    for (const char* name : kFileNames) {
        std::filesystem::remove(temporary_ / name, error);
        if (error) {
            throw_failed(temporary_ / name, "지우지 못했습니다", error);
        }
    }
}

std::unique_ptr<File> DirectoryBackupTarget::create_data() {
    return create_data_file(temporary_);
}

std::unique_ptr<WalStore> DirectoryBackupTarget::wal_store() {
    return std::make_unique<DirectoryWalStore>(temporary_);
}

void DirectoryBackupTarget::publish() {
    rename_directory(temporary_, final_);
    try {
        sync_directory(root_);
    } catch (const StorageError&) {
        // 실패했다고 알릴 백업이 남아 있으면 안 된다.
        rename_directory(final_, temporary_);
        throw;
    }
}

void DirectoryBackupTarget::discard() noexcept {
    std::error_code ignored;
    for (const char* name : kFileNames) {
        std::filesystem::remove(temporary_ / name, ignored);
    }
    std::filesystem::remove(temporary_, ignored);
}

void check_backup_name(const std::string& name) {
    const bool has_bad_byte = std::any_of(name.begin(), name.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F ||
               std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos;
    });
    if (name.empty() || name.size() > kMaxNameBytes || name.front() == '.' ||
        name.back() == '.' || name.back() == ' ' || has_bad_byte || is_reserved_on_windows(name)) {
        throw ExecuteError(ExecuteErrorCode::E019,
                           "백업 이름은 1~100바이트이고, `.`으로 시작하거나 `.`과 빈칸으로 끝날 "
                           "수 없습니다. 제어 문자와 / \\ : * ? \" < > |, NUL 같은 Windows "
                           "예약어도 쓸 수 없습니다");
    }
}

BackupReport back_up(StorageEngine& engine, BackupTarget& target) {
    const auto start = std::chrono::steady_clock::now();
    const auto fail = [](const StorageError& error) {
        return ExecuteError(ExecuteErrorCode::E020, "백업하지 못했습니다. " + problem_text(error));
    };
    try {
        if (target.exists()) {
            throw ExecuteError(ExecuteErrorCode::E019, "같은 이름의 백업이 이미 있습니다");
        }
    } catch (const StorageError& error) {
        throw fail(error);
    }
    engine.checkpoint(CheckpointReason::Backup);

    BackupReport report;
    report.pages = engine.pool().page_count();
    try {
        target.prepare();  // 실패하면 남의 파일이 있을 수 있으므로 지우지 않는다.
    } catch (const StorageError& error) {
        throw fail(error);
    }
    try {
        write_backup(engine, target, report.pages);
    } catch (const StorageError& error) {
        target.discard();
        throw fail(error);
    }
    report.milliseconds = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - start)
                              .count();
    return report;
}

std::string describe(const BackupReport& report) {
    return std::to_string(report.pages) + "페이지, " +
           megabytes(std::uint64_t{report.pages} * kPageSize) + ", " +
           one_decimal(report.milliseconds) + "ms";
}

}  // namespace krql
