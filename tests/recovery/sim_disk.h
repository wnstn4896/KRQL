#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "recovery/storage_engine.h"
#include "recovery/wal_store.h"
#include "storage/file.h"
#include "storage/page.h"

namespace krql {

// 지정한 지점에서 전원이 꺼졌음을 알린다. 이후의 코드는 실행되지 않는다.
struct PowerLoss {};

// 전원이 꺼졌을 때 fsync하지 않은 쓰기를 어떻게 할지
enum class Survival {
    None,     // 모두 사라진다.
    All,      // 모두 남는다(프로세스만 종료된 경우와 같다).
    Sectors,  // 512바이트마다 무작위로 남는다. 순서도 지켜지지 않는다.
    TornLast  // 마지막 쓰기만 앞 절반이 남는다.
};

// 파일 내용과, fsync로 확실히 남은 내용을 따로 가진 가상 디스크.
class SimDisk {
public:
    using Bytes = std::vector<std::uint8_t>;

    static constexpr const char* kData = "krql.db";
    static constexpr const char* kWal = "krql.wal";
    static constexpr const char* kNewWal = "krql.wal.new";

    // 0이 아니면 그 번째 쓰기, 자르기, fsync, 이름 바꾸기에서 전원이 꺼진다. 1부터 센다.
    int power_loss_at = 0;
    int operations = 0;
    int write_error = 0;  // 0이 아니면 쓰기가 이 errno로 실패한다.
    int fsync_error = 0;

    std::unique_ptr<File> create_data() {
        names_[kData] = std::make_shared<Node>();
        return open(kData);
    }
    std::unique_ptr<File> open_data() { return open(kData); }
    std::unique_ptr<WalStore> wal_store() { return std::make_unique<Store>(*this); }

    Bytes& content(const std::string& name) { return names_.at(name)->content; }
    bool exists(const std::string& name) const { return names_.contains(name); }
    void remove(const std::string& name) { names_.erase(name); }

    // 전원이 꺼진 뒤 디스크에 남은 것으로 새 디스크를 만든다.
    std::unique_ptr<SimDisk> after_power_loss(Survival survival, std::mt19937& random) const {
        auto result = std::make_unique<SimDisk>();
        const bool renamed = survival == Survival::All ||
                             (survival != Survival::None && random() % 2 == 0);
        for (const auto& [name, node] : renamed ? names_ : durable_names_) {
            auto copy = std::make_shared<Node>();
            copy->content = node->durable;
            for (std::size_t i = 0; i < node->pending.size(); ++i) {
                const Write& write = node->pending[i];
                const bool last = i + 1 == node->pending.size();
                if (survival == Survival::All || (survival == Survival::TornLast && !last)) {
                    apply(copy->content, write, 0, write.data.size());
                } else if (survival == Survival::TornLast) {
                    if (!write.truncate) {
                        apply(copy->content, write, 0, write.data.size() / 2);
                    }
                } else if (survival == Survival::Sectors) {
                    if (write.truncate) {
                        if (random() % 2 == 0) {
                            apply(copy->content, write, 0, 0);
                        }
                        continue;
                    }
                    constexpr std::size_t kSector = 512;
                    for (std::size_t at = 0; at < write.data.size(); at += kSector) {
                        if (random() % 2 == 0) {
                            apply(copy->content, write, at,
                                  std::min(at + kSector, write.data.size()));
                        }
                    }
                }
            }
            copy->durable = copy->content;
            result->names_[name] = copy;
        }
        result->durable_names_ = result->names_;
        return result;
    }

private:
    struct Write {
        std::size_t offset = 0;  // 자르기라면 새 크기
        Bytes data;
        bool truncate = false;
    };

    struct Node {
        Bytes content;
        Bytes durable;
        std::vector<Write> pending;  // fsync하지 않은 쓰기
    };

    using Names = std::map<std::string, std::shared_ptr<Node>>;

    static void apply(Bytes& content, const Write& write, std::size_t begin, std::size_t end) {
        if (write.truncate) {
            content.resize(write.offset);
            return;
        }
        if (begin == end) {
            return;
        }
        content.resize(std::max(content.size(), write.offset + end));
        std::copy(write.data.begin() + static_cast<std::ptrdiff_t>(begin),
                  write.data.begin() + static_cast<std::ptrdiff_t>(end),
                  content.begin() + static_cast<std::ptrdiff_t>(write.offset + begin));
    }

    void step() {
        if (++operations == power_loss_at) {
            throw PowerLoss{};
        }
    }

    // WAL 규칙: 페이지에 담긴 변경은 이미 디스크에 있는 WAL에 있어야 한다.
    void check_wal_rule(const Bytes& data) const {
        const auto wal = names_.find(kWal);
        if (data.size() != kPageSize || wal == names_.end()) {
            return;
        }
        const Bytes& durable = wal->second->durable;
        const auto u64 = [](const Bytes& bytes, std::size_t offset) {
            std::uint64_t value = 0;
            for (std::size_t i = 0; i < 8; ++i) {
                value |= static_cast<std::uint64_t>(bytes.at(offset + i)) << (8 * i);
            }
            return value;
        };
        const std::uint64_t durable_end = u64(durable, 16) + durable.size() - kWalHeaderSize;
        EXPECT_LE(u64(data, 8), durable_end) << "WAL보다 먼저 쓴 페이지가 있습니다";
    }

    class Handle final : public File {
    public:
        Handle(SimDisk& disk, std::shared_ptr<Node> node, bool is_data)
            : disk_(&disk), node_(std::move(node)), is_data_(is_data) {}

        ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
            const auto begin = static_cast<std::size_t>(offset);
            if (begin >= node_->content.size()) {
                return 0;
            }
            const std::size_t n = std::min(size, node_->content.size() - begin);
            std::memcpy(buffer, node_->content.data() + begin, n);
            return static_cast<ssize_t>(n);
        }
        ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override {
            if (disk_->write_error != 0) {
                errno = disk_->write_error;
                return -1;
            }
            const auto* bytes = static_cast<const std::uint8_t*>(buffer);
            Write write{static_cast<std::size_t>(offset), Bytes(bytes, bytes + size), false};
            if (is_data_) {
                disk_->check_wal_rule(write.data);
            }
            apply(node_->content, write, 0, size);
            node_->pending.push_back(std::move(write));
            disk_->step();
            return static_cast<ssize_t>(size);
        }
        int fsync() override {
            if (disk_->fsync_error != 0) {
                errno = disk_->fsync_error;
                return -1;
            }
            disk_->step();
            node_->durable = node_->content;
            node_->pending.clear();
            return 0;
        }
        int ftruncate(off_t size) override {
            Write write{static_cast<std::size_t>(size), {}, true};
            apply(node_->content, write, 0, 0);
            node_->pending.push_back(std::move(write));
            disk_->step();
            return 0;
        }
        off_t size() override { return static_cast<off_t>(node_->content.size()); }

    private:
        SimDisk* disk_;
        std::shared_ptr<Node> node_;
        bool is_data_;
    };

    class Store final : public WalStore {
    public:
        explicit Store(SimDisk& disk) : disk_(&disk) {}

        std::unique_ptr<File> open() override {
            return disk_->exists(kWal) ? disk_->open(kWal) : nullptr;
        }
        std::unique_ptr<File> create_new() override {
            disk_->names_[kNewWal] = std::make_shared<Node>();
            return disk_->open(kNewWal);
        }
        void publish_new() override {
            disk_->names_[kWal] = disk_->names_.at(kNewWal);
            disk_->names_.erase(kNewWal);
            disk_->step();  // 이름은 바뀌었지만 아직 확실하지 않다.
            disk_->step();  // 폴더 fsync 직전
            disk_->durable_names_ = disk_->names_;
        }
        void remove_new() override { disk_->names_.erase(kNewWal); }

    private:
        SimDisk* disk_;
    };

    std::unique_ptr<File> open(const std::string& name) {
        return std::make_unique<Handle>(*this, names_.at(name), name == kData);
    }

    Names names_;
    Names durable_names_;  // 폴더를 fsync한 때의 이름
};

}  // namespace krql
