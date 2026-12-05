#pragma once

// Random-access readers for the things the importer reads from:
// plain files on disk and files inside a disc image.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>

namespace lapifors {

class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual std::uint64_t size() const = 0;
    // Reads exactly out.size() bytes at offset; returns false on a short read.
    virtual bool read(std::uint64_t offset, std::span<std::uint8_t> out) = 0;
};

class FileByteSource final : public ByteSource {
public:
    static std::unique_ptr<FileByteSource> open(const std::filesystem::path& path);
    std::uint64_t size() const override { return size_; }
    bool read(std::uint64_t offset, std::span<std::uint8_t> out) override;

private:
    std::ifstream file_;
    std::uint64_t size_ = 0;
};

// Reads from bytes in memory (not owned).
class MemoryByteSource final : public ByteSource {
public:
    explicit MemoryByteSource(std::span<const std::uint8_t> data) : data_(data) {}
    std::uint64_t size() const override { return data_.size(); }
    bool read(std::uint64_t offset, std::span<std::uint8_t> out) override;

private:
    std::span<const std::uint8_t> data_;
};

}  // namespace lapifors
