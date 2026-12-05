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

}  // namespace lapifors
