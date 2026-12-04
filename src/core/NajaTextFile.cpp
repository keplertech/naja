// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
//
// SPDX-License-Identifier: Apache-2.0

#include "NajaTextFile.h"

#include <fstream>
#include <iterator>
#include <streambuf>
#include <string>

#include <zlib.h>

#include "NajaException.h"

namespace naja {

namespace {

// A read-only stream buffer inflating a gzip file a chunk at a time.
// inflate() is driven directly rather than through gzread(): it says
// exactly where a gzip member ends, so a file cut short is an error with
// every zlib version (some report it from gzread(), others as a plain end
// of file). Members concatenated in one file (as `cat a.gz b.gz` makes)
// are read one after the other.
//
// A read error is recorded, not thrown: parsers that read through the
// buffer alone (flex's C++ scanner copies only rdbuf()) would never pass
// an exception thrown here on to their caller. checkTextFile() reports it.
class GzipStreamBuf final: public std::streambuf {
  public:
    explicit GzipStreamBuf(const std::filesystem::path& path):
      file_(path, std::ios::binary) {
      if (inflateInit2(&stream_, 16 + MAX_WBITS) != Z_OK) {
        error_ = "cannot initialize zlib"; // LCOV_EXCL_LINE
      }
    }
    ~GzipStreamBuf() override { inflateEnd(&stream_); }
    GzipStreamBuf(const GzipStreamBuf&) = delete;
    GzipStreamBuf& operator=(const GzipStreamBuf&) = delete;

    bool isOpen() const { return file_.is_open(); }
    const std::string& error() const { return error_; }

  protected:
    int_type underflow() override {
      if (gptr() < egptr()) {
        return traits_type::to_int_type(*gptr()); // LCOV_EXCL_LINE
      }
      while (error_.empty() and not finished_) {
        if (stream_.avail_in == 0 and not refill()) {
          if (inMember_) {
            error_ = "unexpected end of file";
          }
          finished_ = true;
          break;
        }
        if (not inMember_) {
          // A member starts: reset the state the previous one left.
          if (inflateReset(&stream_) != Z_OK) {
            error_ = "cannot reset zlib"; // LCOV_EXCL_LINE
            break; // LCOV_EXCL_LINE
          }
          inMember_ = true;
        }
        stream_.next_out = reinterpret_cast<Bytef*>(out_);
        stream_.avail_out = kBufferSize;
        int ret = inflate(&stream_, Z_NO_FLUSH);
        if (ret == Z_STREAM_END) {
          inMember_ = false;
        } else if (ret != Z_OK and ret != Z_BUF_ERROR) {
          error_ = stream_.msg ? stream_.msg : "invalid compressed data";
          break;
        }
        auto produced = kBufferSize - stream_.avail_out;
        if (produced > 0) {
          setg(out_, out_, out_ + produced);
          return traits_type::to_int_type(*gptr());
        }
      }
      return traits_type::eof();
    }

  private:
    bool refill() {
      file_.read(in_, kBufferSize);
      auto count = file_.gcount();
      if (count <= 0) {
        return false;
      }
      stream_.next_in = reinterpret_cast<Bytef*>(in_);
      stream_.avail_in = static_cast<uInt>(count);
      return true;
    }

    static constexpr unsigned kBufferSize = 1 << 16;
    std::ifstream file_;
    z_stream stream_ {};
    bool inMember_ {false};
    bool finished_ {false};
    std::string error_ {};
    char in_[kBufferSize];
    char out_[kBufferSize];
};

class GzipStream final: public std::istream {
  public:
    explicit GzipStream(const std::filesystem::path& path):
      std::istream(nullptr), buf_(path) { rdbuf(&buf_); }
    bool isOpen() const { return buf_.isOpen(); }
    const std::string& error() const { return buf_.error(); }
  private:
    GzipStreamBuf buf_;
};

} // namespace

bool isGzipFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  unsigned char magic[2] = {0, 0};
  file.read(reinterpret_cast<char*>(magic), 2);
  return file.gcount() == 2 and magic[0] == 0x1f and magic[1] == 0x8b;
}

std::unique_ptr<std::istream> openTextFile(const std::filesystem::path& path) {
  if (isGzipFile(path)) {
    auto stream = std::make_unique<GzipStream>(path);
    if (not stream->isOpen()) {
      return nullptr; // LCOV_EXCL_LINE
    }
    return stream;
  }
  auto file = std::make_unique<std::ifstream>(path);
  if (not file->is_open()) {
    return nullptr;
  }
  return file;
}

void checkTextFile(const std::istream& stream, const std::filesystem::path& path) {
  if (auto gzip = dynamic_cast<const GzipStream*>(&stream)) {
    if (not gzip->error().empty()) {
      throw NajaException(
        path.string() + ": failed to decompress gzip input: " + gzip->error());
    }
  }
}

std::string readTextFile(const std::filesystem::path& path) {
  // A plain file is read as its bytes, line endings included.
  std::unique_ptr<std::istream> stream;
  if (isGzipFile(path)) {
    stream = openTextFile(path);
  } else {
    auto file = std::make_unique<std::ifstream>(path, std::ios::binary);
    if (file->is_open()) {
      stream = std::move(file);
    }
  }
  if (not stream) {
    throw NajaException("cannot open file: " + path.string());
  }
  std::string text(
    (std::istreambuf_iterator<char>(*stream)), std::istreambuf_iterator<char>());
  checkTextFile(*stream, path);
  return text;
}

} // namespace naja
