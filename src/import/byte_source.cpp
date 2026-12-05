#include "import/byte_source.h"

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

}  // namespace lapifors
