#include "storage/page_file.h"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

std::shared_ptr<Disk> formatted_disk() {
    auto disk = std::make_shared<Disk>();
    PageFile::format(open_fake(disk));
    return disk;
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
    // fcntl 잠금은 프로세스 단위라서 실제로 다른 프로세스에서 열어 본다.
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        int result = 1;
        try {
            open_database(temp.path());
        } catch (const StorageError& error) {
            result = error.code() == StorageErrorCode::S009 ? 0 : 2;
        }
        ::_exit(result);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

}  // namespace
}  // namespace krql
