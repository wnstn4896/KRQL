#include "storage/page_file.h"

#include <gtest/gtest.h>

#include <thread>

#include "storage/platform_test_util.h"
#include "storage/platform.h"
#include "storage/storage_test_util.h"

namespace krql {
namespace {

std::shared_ptr<Disk> formatted_disk() {
    auto disk = std::make_shared<Disk>();
    PageFile::format(open_fake(disk));
    return disk;
}

std::unique_ptr<File> publish_new_wal(const std::filesystem::path& directory,
                                      const std::string& text) {
    auto file = create_new_wal_file(directory);
    write_all(*file, bytes(text), 0, "시험");
    sync_file(*file, "시험");
    publish_new_wal_file(directory);
    return file;
}

std::string content(File& file) {
    std::vector<std::uint8_t> found(100);
    found.resize(read_up_to(file, found, 0, "시험"));
    return {found.begin(), found.end()};
}

void edit_header(Disk& disk, std::size_t offset, std::uint32_t value) {
    Page page;
    std::copy_n(disk.content.begin(), kPageSize, page.begin());
    store_u32(page, offset, value);
    update_checksum(page);
    std::copy(page.begin(), page.end(), disk.content.begin());
}

void expect_load_error(StorageErrorCode code, const std::shared_ptr<Disk>& disk) {
    expect_storage_error(code, [&] { PageFile::load(open_fake(disk)); });
}

TEST(PageFile, FormatWritesSpecHeader) {
    const auto disk = formatted_disk();
    const Page expected = spec_page("page-header");
    ASSERT_EQ(disk->content.size(), kPageSize);
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), disk->content.begin()));
    EXPECT_NO_THROW(PageFile::load(open_fake(disk)));
}

TEST(PageFile, RejectsForeignFiles) {
    expect_load_error(StorageErrorCode::S001, std::make_shared<Disk>());
    auto disk = std::make_shared<Disk>();
    disk->content.assign(20000, 'x');
    expect_load_error(StorageErrorCode::S001, disk);
}

TEST(PageFile, RejectsUnsupportedVersionAndPageSize) {
    auto version = formatted_disk();
    edit_header(*version, 28, 2);
    expect_load_error(StorageErrorCode::S002, version);
    auto size = formatted_disk();
    edit_header(*size, 32, 4096);
    expect_load_error(StorageErrorCode::S002, size);
}

TEST(PageFile, RejectsDamagedAndTruncatedHeader) {
    auto damaged = formatted_disk();
    damaged->content[5000] ^= 1;
    expect_load_error(StorageErrorCode::S003, damaged);
    auto truncated = formatted_disk();
    truncated->content.resize(4096);
    expect_load_error(StorageErrorCode::S005, truncated);
}

TEST(PageFile, FileMayBeLargerButNotSmallerThanPageCount) {
    auto disk = formatted_disk();
    edit_header(*disk, 36, 3);
    disk->content.resize(3 * kPageSize - 1);
    expect_load_error(StorageErrorCode::S005, disk);
    disk->content.resize(3 * kPageSize);
    EXPECT_NO_THROW(PageFile::load(open_fake(disk)));
    disk->content.resize(3 * kPageSize + 100);
    EXPECT_NO_THROW(PageFile::load(open_fake(disk)));
}

TEST(PageFile, ContinuesAfterInterruptsAndPartialTransfers) {
    auto disk = std::make_shared<Disk>();
    disk->max_transfer = 1000;
    disk->interrupts = 2;
    PageFile file = PageFile::format(open_fake(disk));
    Page page;
    init_slotted_page(page, 1);
    SlottedPage(page).insert(bytes("abc"));
    disk->interrupts = 3;
    file.write(1, page);
    Page loaded;
    disk->interrupts = 3;
    file.read(1, loaded);
    EXPECT_EQ(loaded, page);
    disk->interrupts = 1;
    EXPECT_NO_THROW(file.sync());
}

TEST(PageFile, ReadingPastEndIsS005) {
    PageFile file = PageFile::format(open_fake(std::make_shared<Disk>()));
    Page page;
    expect_storage_error(StorageErrorCode::S005, [&] { file.read(1, page); });
}

TEST(PageFile, FsyncFailureStopsEverything) {
    auto disk = std::make_shared<Disk>();
    PageFile file = PageFile::format(open_fake(disk));
    disk->fsync_error = EIO;
    expect_storage_error(StorageErrorCode::S006, [&] { file.sync(); });
    // 디스크가 다시 정상이 되어도 계속 거부한다.
    disk->fsync_error = 0;
    Page page;
    init_slotted_page(page, 1);
    expect_storage_error(StorageErrorCode::S006, [&] { file.sync(); });
    expect_storage_error(StorageErrorCode::S006, [&] { file.write(1, page); });
    expect_storage_error(StorageErrorCode::S006, [&] { file.read(0, page); });
}

// ---- 실제 파일 ----

TEST(DataFile, CreatesFolderAndReopens) {
    const TempDirectory temp;
    const auto directory = temp.path() / "data";
    { create_database(directory); }
    EXPECT_EQ(std::filesystem::file_size(directory / "krql.db"), kPageSize);
    EXPECT_NO_THROW(open_database(directory));
}

TEST(DataFile, DoesNotOverwriteOrInventFiles) {
    const TempDirectory temp;
    expect_storage_error(StorageErrorCode::S006, [&] { open_database(temp.path()); });
    { create_database(temp.path()); }
    expect_storage_error(StorageErrorCode::S006, [&] { create_database(temp.path()); });
    EXPECT_NO_THROW(open_database(temp.path()));
}

TEST(DataFile, SecondProcessIsRejected) {
    const TempDirectory temp;
    const PageFile file = create_database(temp.path());
    EXPECT_EQ(error_in_other_process([&] { open_database(temp.path()); }),
              StorageErrorCode::S009);
}

TEST(DataFile, ReadersShareButExcludeWriter) {
    const TempDirectory temp;
    { create_database(temp.path()); }
    const auto reader = open_data_file(temp.path(), true);
    EXPECT_EQ(error_in_other_process([&] { open_data_file(temp.path(), true); }), std::nullopt);
    EXPECT_EQ(error_in_other_process([&] { open_data_file(temp.path()); }),
              StorageErrorCode::S009);
}

TEST(DataFile, LockDoesNotBlockCopyingTheFile) {
    const TempDirectory temp;
    const auto data = create_data_file(temp.path());
    write_all(*data, bytes("데이터"), 0, "시험");
    std::ifstream copy(temp.path() / "krql.db", std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(copy), {}), "데이터");
}

// 체크포인트와 같은 상황: 이전 WAL과 새 WAL이 모두 열려 있다.
TEST(Platform, RenameReplacesOpenFile) {
    const TempDirectory temp;
    // 바꾸다 만 파일의 내용이 남아 있으면 비우고 시작한다.
    std::ofstream(temp.path() / "krql.wal.new") << "이전에 쓰다 만 긴 내용";
    { publish_new_wal(temp.path(), "하나"); }
    ASSERT_EQ(content(*open_wal_file(temp.path(), true)), "하나");
    const auto old_file = open_wal_file(temp.path(), false);
    const auto reader = open_wal_file(temp.path(), true);
    const auto new_file = publish_new_wal(temp.path(), "둘");
    write_all(*new_file, bytes("셋"), 3, "시험");  // 이름을 바꾼 뒤에도 같은 파일이다.
    sync_file(*new_file, "시험");
    EXPECT_EQ(content(*old_file), "하나");
    EXPECT_EQ(content(*open_wal_file(temp.path(), true)), "둘셋");
    EXPECT_FALSE(std::filesystem::exists(temp.path() / "krql.wal.new"));
    EXPECT_NO_THROW(remove_new_wal_file(temp.path()));
}

#ifdef _WIN32
// 백신처럼 삭제 공유 없이 파일을 잡은 프로그램이 곧 놓으면 이름을 바꿀 수 있어야 한다.
TEST(Platform, RenameWaitsForBusyFile) {
    const TempDirectory temp;
    const auto folder = temp.path() / "가";
    std::filesystem::create_directory(folder);
    std::ofstream(folder / "하나") << "x";
    const auto while_busy = [&](const std::filesystem::path& held, auto rename) {
        const HANDLE handle = ::CreateFileW(held.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                            OPEN_EXISTING, 0, nullptr);
        ASSERT_NE(handle, INVALID_HANDLE_VALUE);
        std::thread release([handle] {
            ::Sleep(200);
            ::CloseHandle(handle);
        });
        EXPECT_NO_THROW(rename());
        release.join();
    };
    while_busy(folder / "하나", [&] { rename_file(folder / "하나", folder / "둘"); });
    while_busy(folder / "둘", [&] { rename_directory(folder, temp.path() / "나"); });
    EXPECT_TRUE(std::filesystem::exists(temp.path() / "나" / "둘"));
}
#endif

TEST(Platform, FailuresAreStorageErrors) {
    const TempDirectory temp;
    const auto missing = temp.path() / "없음";
    expect_storage_error(StorageErrorCode::S006, [&] { rename_file(missing, temp.path() / "가"); });
    expect_storage_error(StorageErrorCode::S006,
                         [&] { rename_directory(missing, temp.path() / "가"); });
    expect_storage_error(StorageErrorCode::S006, [&] { sync_directory(missing); });
    expect_storage_error(StorageErrorCode::S006, [&] { open_file(missing, OpenMode::ReadOnly); });
    { open_file(missing, OpenMode::CreateNew); }
    expect_storage_error(StorageErrorCode::S006, [&] { open_file(missing, OpenMode::CreateNew); });
    const auto read_only = open_file(missing, OpenMode::ReadOnly);
    expect_storage_error(StorageErrorCode::S006,
                         [&] { write_all(*read_only, bytes("가"), 0, "시험"); });
}

TEST(Platform, ReadsAndWritesBeyondFourGigabytes) {
    const TempDirectory temp;
    const auto path = temp.path() / "큰 파일";
    const auto file = open_file(path, OpenMode::CreateNew);
    make_sparse(path);
    constexpr off_t kFar = (off_t{1} << 32) + 123;
    write_all(*file, bytes("앞"), 123, "시험");
    write_all(*file, bytes("뒤"), kFar, "시험");
    EXPECT_EQ(file_size(*file, "시험"), kFar + 3);
    std::vector<std::uint8_t> found(8);
    ASSERT_EQ(read_up_to(*file, found, kFar, "시험"), 3U);
    EXPECT_EQ(std::string(found.begin(), found.begin() + 3), "뒤");
    ASSERT_EQ(read_up_to(*file, found, 123, "시험"), 8U);
    EXPECT_EQ(std::string(found.begin(), found.begin() + 3), "앞");
    ASSERT_EQ(file->ftruncate(kFar - 1), 0);
    EXPECT_EQ(file_size(*file, "시험"), kFar - 1);
    EXPECT_EQ(read_up_to(*file, found, kFar, "시험"), 0U);
}

}  // namespace
}  // namespace krql
