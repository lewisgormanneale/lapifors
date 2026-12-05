#include "import/byte_source.h"

#include <algorithm>

namespace lapifors {

std::unique_ptr<FileByteSource> FileByteSource::open(const std::filesystem::path& path) {
    auto src = std::unique_ptr<FileByteSource>(new FileByteSource());
    src->file_.open(path, std::ios::binary);
    if (!src->file_) return nullptr;
    src->file_.seekg(0, std::ios::end);
    src->size_ = static_cast<std::uint64_t>(src->file_.tellg());
    return src;
}

bool FileByteSource::read(std::uint64_t offset, std::span<std::uint8_t> out) {
    if (offset > size_ || out.size() > size_ - offset) return false;
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    file_.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return static_cast<std::size_t>(file_.gcount()) == out.size();
}

bool MemoryByteSource::read(std::uint64_t offset, std::span<std::uint8_t> out) {
    if (offset > data_.size() || out.size() > data_.size() - offset) return false;
    std::copy_n(data_.begin() + static_cast<std::ptrdiff_t>(offset), out.size(), out.begin());
    return true;
}

}  // namespace lapifors
