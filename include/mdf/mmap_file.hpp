#pragma once

#include <cerrno>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace mdf {

class MMapFile {
 public:
  explicit MMapFile(std::string_view path) {
    fd_ = ::open(std::string(path).c_str(), O_RDONLY);
    if (fd_ < 0) {
      throw std::system_error(errno, std::generic_category(), "open");
    }

    struct stat st {};
    if (::fstat(fd_, &st) != 0) {
      const int err = errno;
      ::close(fd_);
      throw std::system_error(err, std::generic_category(), "fstat");
    }
    if (st.st_size < 0) {
      ::close(fd_);
      throw std::runtime_error("negative file size");
    }

    size_ = static_cast<std::size_t>(st.st_size);
    if (size_ == 0) {
      return;
    }

    data_ = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
    if (data_ == MAP_FAILED) {
      data_ = nullptr;
      const int err = errno;
      ::close(fd_);
      throw std::system_error(err, std::generic_category(), "mmap");
    }
  }

  MMapFile(const MMapFile&) = delete;
  MMapFile& operator=(const MMapFile&) = delete;

  MMapFile(MMapFile&& other) noexcept
      : fd_(other.fd_), size_(other.size_), data_(other.data_) {
    other.fd_ = -1;
    other.size_ = 0;
    other.data_ = nullptr;
  }

  MMapFile& operator=(MMapFile&& other) noexcept {
    if (this != &other) {
      close();
      fd_ = other.fd_;
      size_ = other.size_;
      data_ = other.data_;
      other.fd_ = -1;
      other.size_ = 0;
      other.data_ = nullptr;
    }
    return *this;
  }

  ~MMapFile() { close(); }

  [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
    return {static_cast<const std::byte*>(data_), size_};
  }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }

 private:
  void close() noexcept {
    if (data_ != nullptr) {
      ::munmap(data_, size_);
      data_ = nullptr;
    }
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  int fd_ = -1;
  std::size_t size_ = 0;
  void* data_ = nullptr;
};

}  // namespace mdf
