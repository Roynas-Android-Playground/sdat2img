/*
 * This is a C++ equivalent version of the original sdat2img, which was
 * originally written in Python by xpirt, luxi78, and howellzhu.
 *
 */

// Must come before any system header: without it, off_t is 32-bit on x86
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef HAVE_BROTLI
#include <brotli/decode.h>
#endif

// zlib-ng is about twice as fast. Its native API is the same, plus a prefix.
#ifdef HAVE_ZLIB_NG
#include <zlib-ng.h>
#define ZLIB(name) zng_##name
using ZlibStream = zng_stream;
#elif defined(HAVE_ZLIB)
#include <zlib.h>
#define ZLIB(name) name
using ZlibStream = z_stream;
#endif

#if defined(__unix__) || defined(__APPLE__)
#define HAS_POSIX_IO
#include <fcntl.h>
#include <unistd.h>
#endif

constexpr static std::string_view DEFAULT_OUTPUT = "system.img";
constexpr static int BLOCK_SIZE = 4096;
constexpr static size_t IO_BUFFER_SIZE = 4 * 1024 * 1024;
using FileSizeT = std::fstream::off_type;

// Define likely/unlikely based on the compiler used
// FOR MAX PERFORMANCE
#if defined(__GNUC__) || defined(__clang__)
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#else
#define likely(x) (x)
#define unlikely(x) (x)
#endif

struct TextFile;

// Represents the transfer.list file
struct TransferList {
  enum class Command { Erase, New, Zero };
  struct ByteSegments;
  using OperationsList = std::multimap<Command, ByteSegments>;

  struct ByteSegments {
  private:
    FileSizeT _begin;
    FileSizeT _end;

  public:
    ByteSegments(FileSizeT begin, FileSizeT end) : _begin(begin), _end(end) {}

    [[nodiscard]] FileSizeT end() const noexcept { return _end; }
    [[nodiscard]] FileSizeT begin() const noexcept { return _begin; }
    [[nodiscard]] FileSizeT size() const noexcept { return _end - _begin; }
  };

private:
  // Version of the transfer.list scheme.
  int version{};
  // Commands list
  OperationsList commands;

public:
  // parser taking an opened transfer list file.
  void parse(TextFile &transfer_list);
  // Highest block touched by any command, which is the size of the image.
  [[nodiscard]] FileSizeT max() const;
  // Ranges to fill from the new data file, in file order. Neighbours are
  // merged, as the OTA tools split them every 1024 blocks.
  [[nodiscard]] std::vector<ByteSegments> newRanges() const;

  // Convert string to Operations, throwing an error if invalid.
  static Command toOperations(const std::string &command) {
    if (command == "erase") {
      return Command::Erase;
    } else if (command == "new") {
      return Command::New;
    } else if (command == "zero") {
      return Command::Zero;
    } else {
      throw std::invalid_argument("Invalid operation: " + command);
    }
  }
};

// Declare a exception within file operations failure
class IOException : public std::runtime_error {
public:
  explicit IOException(const std::filesystem::path &path,
                       const std::string &message)
      : std::runtime_error("Couldn't " + message + " file: " + path.string()) {}
  IOException(const std::filesystem::path &path, const std::string &message,
              int error)
      : std::runtime_error("Couldn't " + message + " file: " + path.string() +
                           ": " + std::strerror(error)) {}
};

// Represent a text file with lines
struct TextFile {
private:
  std::unique_ptr<std::istream> file;
  int line_num{};
  std::filesystem::path path;

public:
  explicit TextFile(const std::filesystem::path &path)
      : TextFile(std::make_unique<std::ifstream>(path), path) {}
  // For text which isn't in a file. The path is only for the error messages.
  TextFile(std::unique_ptr<std::istream> stream,
           const std::filesystem::path &path)
      : file(std::move(stream)), path(path) {
    if (unlikely(!*file)) {
      throw IOException(path, "open");
    }
  }

  template <typename T = std::string> bool takeOneLine(T *out) {
    std::string line;
    std::stringstream stream;
    if (unlikely(!getline(*file, line))) {
      return false;
    }
    ++line_num;
    if constexpr (std::is_same_v<T, std::string>) {
      *out = line;
      return true;
    } else {
      stream << line;
      if (likely(stream >> *out)) {
        return true;
      }
      std::cerr << "Couldn't convert line to type T";
      return false;
    }
  }
  void ignoreLine() {
    std::string line;
    if (likely(getline(*file, line))) {
      ++line_num;
    }
  }
  template <int X> void ignoreLine() {
    for (int i = 0; i < X; ++i) {
      ignoreLine();
    }
  }

  std::string current() const noexcept {
    std::stringstream stream;
    stream << "Line " << line_num << " of file: " << path;
    return stream.str();
  }

  // Disable move constructors
  TextFile(TextFile &&) = delete;
  TextFile &operator=(TextFile &&) = delete;
};

// Create exception with the TextFile object
class TextFileError : public std::runtime_error {
public:
  explicit TextFileError(const TextFile &file, const std::string &message)
      : std::runtime_error(message + ". Parser is at " + file.current()) {}
};

// Helper function like in GTest.
template <typename IntT>
inline void expected_eq(const std::string_view expection, const IntT l_op,
                        const IntT r_op) {
  std::cerr << "Expected " << expection << ", but " << l_op << " != " << r_op
            << std::endl;
}
#define EXPECTED_EQ(l_op, r_op) expected_eq(#l_op " == " #r_op, l_op, r_op)
#define ABORT_PARSING_IF(tfile, cond)                                          \
  if (unlikely((cond))) {                                                      \
    throw TextFileError(tfile,                                                 \
                        "Couldn't parse line, " #cond " condition has met");   \
  }

inline std::vector<std::string> split(const std::string &str,
                                      const char &delimiter) {
  std::vector<std::string> tokens;
  std::stringstream ss(str);
  std::string token;
  while (getline(ss, token, delimiter)) {
    tokens.emplace_back(token);
  }
  return tokens;
}

std::vector<FileSizeT> parseRanges(const std::string &src) {
  std::vector<std::string> src_set = split(src, ',');
  std::vector<FileSizeT> ret;

  std::transform(src_set.begin(), src_set.end(), std::back_inserter(ret),
                 [&src_set](const auto &src) {
                   FileSizeT num = 0;
                   std::stringstream ss(src);
                   if (unlikely(!(ss >> num))) {
                     throw std::invalid_argument(
                         "Error parsing following data to rangeset: " + src);
                   }
                   return num;
                 });
  if (unlikely(ret.size() != ret[0] + 1)) {
    EXPECTED_EQ(ret.size(), static_cast<size_t>(ret[0] + 1));
    return {};
  }
  if (unlikely((ret.size() - 1) % 2 != 0)) {
    EXPECTED_EQ(ret.size() % 2, static_cast<size_t>(0));
    return {};
  }
  // Remove first element
  ret.erase(ret.begin());
  return ret;
}

void TransferList::parse(TextFile &transfer_list) {
  std::string line;
  std::vector<FileSizeT> nums;

  // First line is the version
  if (unlikely(!transfer_list.takeOneLine(&version))) {
    throw TextFileError(transfer_list, "Failed to read version");
  }
  switch (version) {
  case 1:
    std::cout << "Android 5.0 detected" << std::endl;
    break;
  case 2:
    std::cout << "Android 5.1 detected" << std::endl;
    break;
  case 3:
    std::cout << "Android 6.x detected" << std::endl;
    break;
  case 4:
    std::cout << "Android 7.x or above detected" << std::endl;
    break;
  default:
    throw TextFileError(transfer_list,
                        "Unknown version: " + std::to_string(version));
  }

  // Second line is total number of blocks. Ignore it though.
  // We are going to calculate it by ourselves.
  transfer_list.ignoreLine();

  // Skip those 2 lines if version >= 2
  if (version >= 2) {
    transfer_list.ignoreLine<2>();
  }

  // Loop through all lines
  while (transfer_list.takeOneLine(&line)) {
    const auto &split_line = split(line, ' ');
    ABORT_PARSING_IF(transfer_list, split_line.size() != 2);
    nums = parseRanges(split_line[1]);
    ABORT_PARSING_IF(transfer_list, nums.empty());
    const auto command = toOperations(split_line[0]);

    for (size_t i = 0; i < nums.size(); i += 2) {
      ABORT_PARSING_IF(transfer_list, nums[i] < 0 || nums[i + 1] < nums[i]);
      ABORT_PARSING_IF(transfer_list,
                       nums[i + 1] >
                           std::numeric_limits<FileSizeT>::max() / BLOCK_SIZE);
      commands.emplace(command,
                       TransferList::ByteSegments(nums[i], nums[i + 1]));
    }
  }
  ABORT_PARSING_IF(transfer_list, commands.empty());
  std::cout << "Parsed " << commands.size() << " commands" << std::endl;
}

FileSizeT TransferList::max() const {
  return std::max_element(commands.begin(), commands.end(),
                          [](const auto &a, const auto &b) {
                            return a.second.end() < b.second.end();
                          })
      ->second.end();
}

std::vector<TransferList::ByteSegments> TransferList::newRanges() const {
  std::vector<ByteSegments> ranges;
  // Equal keys of a multimap keep their insertion order
  const auto [first, last] = commands.equal_range(Command::New);
  for (auto it = first; it != last; ++it) {
    const ByteSegments &seg = it->second;
    if (!ranges.empty() && ranges.back().end() == seg.begin()) {
      ranges.back() = ByteSegments(ranges.back().begin(), seg.end());
    } else {
      ranges.emplace_back(seg);
    }
  }
  return ranges;
}

// Something to read data from, in order
class DataSource {
public:
  virtual ~DataSource() = default;

  // Returns less than size only at the end of the data
  virtual size_t read(uint8_t *data, size_t size) = 0;

  // Call this after reading everything that is needed. Throws if what has been
  // read turns out to be damaged.
  virtual void finish() {}
};

#ifdef HAS_POSIX_IO

// Sequential reader for a file
class InputFile : public DataSource {
public:
  explicit InputFile(const std::filesystem::path &path)
      : path(path), fd(open(path.c_str(), O_RDONLY)) {
    if (unlikely(fd < 0)) {
      throw IOException(path, "open", errno);
    }
#ifdef POSIX_FADV_SEQUENTIAL
    // Only a hint, so failing (on a pipe, for example) is fine. No WILLNEED:
    // that would read everything in, even if it ends up being reflinked.
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
  }
  ~InputFile() override { close(fd); }
  InputFile(const InputFile &) = delete;
  InputFile &operator=(const InputFile &) = delete;

  size_t read(uint8_t *data, size_t size) override {
    size_t done = 0;
    while (done < size) {
      const ssize_t ret = ::read(fd, data + done, size - done);
      if (ret < 0) {
        if (errno == EINTR) {
          continue;
        }
        throw IOException(path, "read", errno);
      }
      if (ret == 0) {
        break;
      }
      done += static_cast<size_t>(ret);
    }
    return done;
  }

  void seek(FileSizeT offset) {
    if (unlikely(lseek(fd, offset, SEEK_SET) < 0)) {
      throw IOException(path, "seek", errno);
    }
  }

private:
  friend class OutputImage;
  std::filesystem::path path;
  int fd;
};

// The image being written. Blocks that are never written stay as holes.
class OutputImage {
public:
  OutputImage(const std::filesystem::path &path, FileSizeT size)
      : path(path), fd(open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666)) {
    if (unlikely(fd < 0)) {
      throw IOException(path, "open", errno);
    }
    if (unlikely(ftruncate(fd, size) != 0)) {
      const int error = errno;
      discard();
      throw IOException(path, "resize", error);
    }
  }
  ~OutputImage() {
    if (fd >= 0) {
      ::close(fd);
    }
  }
  OutputImage(const OutputImage &) = delete;
  OutputImage &operator=(const OutputImage &) = delete;

  void write(const uint8_t *data, size_t size, FileSizeT offset) {
    while (size > 0) {
      const ssize_t ret = pwrite(fd, data, size, offset);
      if (ret < 0) {
        if (errno == EINTR) {
          continue;
        }
        throw IOException(path, "write", errno);
      }
      data += ret;
      size -= static_cast<size_t>(ret);
      offset += ret;
    }
  }

  // Copies from the current position of the input inside the kernel, which
  // shares the blocks instead on filesystems with reflinks (btrfs, XFS).
  // Returns the bytes copied, and leaves the rest to the caller: either this
  // isn't supported here, or read()/write() will report the actual error.
  FileSizeT copyFrom([[maybe_unused]] InputFile &input,
                     [[maybe_unused]] FileSizeT offset,
                     [[maybe_unused]] FileSizeT size) {
    FileSizeT done = 0;
#ifdef HAVE_COPY_FILE_RANGE
    constexpr FileSizeT kMaxChunk = 1024 * 1024 * 1024;
    while (done < size) {
      off_t position = offset + done;
      const ssize_t ret = copy_file_range(
          input.fd, nullptr, fd, &position,
          static_cast<size_t>(std::min(size - done, kMaxChunk)), 0);
      if (ret < 0 && errno == EINTR) {
        continue;
      }
      if (ret <= 0) {
        break;
      }
      done += ret;
    }
#endif
    return done;
  }

  void close() {
    const int ret = ::close(fd);
    fd = -1;
    if (unlikely(ret != 0)) {
      throw IOException(path, "close", errno);
    }
  }

  // Don't leave a half-written image behind
  void discard() noexcept {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }

private:
  std::filesystem::path path;
  int fd;
};

#else // HAS_POSIX_IO

class InputFile : public DataSource {
public:
  explicit InputFile(const std::filesystem::path &path)
      : path(path), file(path, std::ios::binary) {
    if (unlikely(!file)) {
      throw IOException(path, "open");
    }
  }

  size_t read(uint8_t *data, size_t size) override {
    file.read(reinterpret_cast<char *>(data),
              static_cast<std::streamsize>(size));
    if (unlikely(file.bad())) {
      throw IOException(path, "read");
    }
    return static_cast<size_t>(file.gcount());
  }

  void seek(FileSizeT offset) {
    file.clear();
    file.seekg(offset, std::ios::beg);
    if (unlikely(!file)) {
      throw IOException(path, "seek");
    }
  }

private:
  std::filesystem::path path;
  std::ifstream file;
};

class OutputImage {
public:
  OutputImage(const std::filesystem::path &path, FileSizeT size)
      : path(path), image_size(size), file(path, std::ios::binary) {
    if (unlikely(!file)) {
      throw IOException(path, "open");
    }
  }

  void write(const uint8_t *data, size_t size, FileSizeT offset) {
    file.seekp(offset, std::ios::beg);
    file.write(reinterpret_cast<const char *>(data),
               static_cast<std::streamsize>(size));
    if (unlikely(!file)) {
      throw IOException(path, "write");
    }
  }

  FileSizeT copyFrom(InputFile & /*input*/, FileSizeT /*offset*/,
                     FileSizeT /*size*/) {
    return 0;
  }

  void close() {
    file.close();
    if (unlikely(!file)) {
      throw IOException(path, "close");
    }
    std::filesystem::resize_file(path, image_size);
  }

  void discard() noexcept {
    std::error_code ec;
    file.close();
    std::filesystem::remove(path, ec);
  }

private:
  std::filesystem::path path;
  FileSizeT image_size;
  std::ofstream file;
};

#endif // HAS_POSIX_IO

// Fill the ranges from an uncompressed new data file, inside the kernel if
// possible
void copyRanges(InputFile &input, OutputImage &image,
                const std::vector<TransferList::ByteSegments> &ranges) {
  std::vector<uint8_t> buffer;
  for (const auto &range : ranges) {
    FileSizeT offset = range.begin() * BLOCK_SIZE;
    const FileSizeT end = range.end() * BLOCK_SIZE;

    offset += image.copyFrom(input, offset, end - offset);
    while (offset < end) {
      buffer.resize(IO_BUFFER_SIZE);
      const size_t size =
          input.read(buffer.data(), static_cast<size_t>(std::min<FileSizeT>(
                                        end - offset, IO_BUFFER_SIZE)));
      if (unlikely(size == 0)) {
        throw std::runtime_error("New data file is truncated");
      }
      image.write(buffer.data(), size, offset);
      offset += static_cast<FileSizeT>(size);
    }
  }
}

// Spreads a contiguous stream of data over the ranges of the image
class RangeWriter {
public:
  RangeWriter(OutputImage &image,
              const std::vector<TransferList::ByteSegments> &ranges)
      : image(image), range(ranges.begin()), last(ranges.end()) {}

  void write(const uint8_t *data, size_t size) {
    while (size > 0 && range != last) {
      const FileSizeT room = range->size() * BLOCK_SIZE - filled;
      const auto chunk =
          static_cast<size_t>(std::min(room, static_cast<FileSizeT>(size)));
      image.write(data, chunk, range->begin() * BLOCK_SIZE + filled);
      data += chunk;
      size -= chunk;
      filled += static_cast<FileSizeT>(chunk);
      if (filled == range->size() * BLOCK_SIZE) {
        ++range;
        filled = 0;
      }
    }
    extra += size;
  }

  // Whether every range has been filled
  [[nodiscard]] bool done() const noexcept { return range == last; }
  // Bytes that had no range to go to
  [[nodiscard]] size_t extraBytes() const noexcept { return extra; }

private:
  OutputImage &image;
  std::vector<TransferList::ByteSegments>::const_iterator range, last;
  FileSizeT filled = 0;
  size_t extra = 0;
};

// Writes on its own thread, so that decoding rarely has to wait for the disk
class BackgroundWriter {
public:
  explicit BackgroundWriter(RangeWriter &writer) : writer(writer) {
    for (auto &buffer : buffers) {
      buffer.data.resize(IO_BUFFER_SIZE);
    }
    thread = std::thread(&BackgroundWriter::run, this);
  }
  ~BackgroundWriter() { stop(); }
  BackgroundWriter(const BackgroundWriter &) = delete;
  BackgroundWriter &operator=(const BackgroundWriter &) = delete;

  // Get a free buffer of IO_BUFFER_SIZE. Throws if a previous write failed.
  uint8_t *acquire() {
    std::unique_lock<std::mutex> lock(mutex);
    changed.wait(lock, [this] { return queued < buffers.size() || error; });
    if (unlikely(error != nullptr)) {
      std::rethrow_exception(error);
    }
    return buffers[head].data.data();
  }

  // Queue the acquired buffer for writing
  void submit(size_t size) {
    {
      const std::lock_guard<std::mutex> lock(mutex);
      buffers[head].size = size;
      head = (head + 1) % buffers.size();
      ++queued;
    }
    changed.notify_all();
  }

  // Wait for everything to be written. Throws if that failed.
  void finish() {
    stop();
    if (unlikely(error != nullptr)) {
      std::rethrow_exception(error);
    }
  }

private:
  struct Buffer {
    std::vector<uint8_t> data;
    size_t size = 0;
  };

  void stop() {
    {
      const std::lock_guard<std::mutex> lock(mutex);
      stopping = true;
    }
    changed.notify_all();
    if (thread.joinable()) {
      thread.join();
    }
  }

  void run() {
    for (size_t tail = 0;; tail = (tail + 1) % buffers.size()) {
      {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [this] { return queued > 0 || stopping; });
        if (queued == 0) {
          return;
        }
      }
      std::exception_ptr failure;
      try {
        writer.write(buffers[tail].data.data(), buffers[tail].size);
      } catch (...) {
        failure = std::current_exception();
      }
      {
        const std::lock_guard<std::mutex> lock(mutex);
        --queued;
        error = failure;
      }
      changed.notify_all();
      if (unlikely(failure != nullptr)) {
        return;
      }
    }
  }

  RangeWriter &writer;
  std::array<Buffer, 4> buffers;
  size_t head = 0;
  size_t queued = 0;
  bool stopping = false;
  std::exception_ptr error;
  std::mutex mutex;
  std::condition_variable changed;
  std::thread thread;
};

// Fill the ranges from data which has to go through us, for decompression
void streamRanges(DataSource &input, OutputImage &image,
                  const std::vector<TransferList::ByteSegments> &ranges) {
  RangeWriter writer(image, ranges);
  BackgroundWriter background(writer);
  size_t size = 0;

  do {
    size = input.read(background.acquire(), IO_BUFFER_SIZE);
    background.submit(size);
  } while (size == IO_BUFFER_SIZE);
  background.finish();
  input.finish();

  if (unlikely(!writer.done())) {
    throw std::runtime_error(
        "New data file is shorter than what the transfer list needs");
  }
  if (unlikely(writer.extraBytes() > 0)) {
    std::cerr << "Warning: Ignored " << writer.extraBytes()
              << " extra bytes of new data. Is this the right transfer list?"
              << std::endl;
  }
}

// Reads a source on its own thread, so that decoding rarely has to wait for the
// disk. Starts on the first use.
class ReadAhead {
public:
  explicit ReadAhead(std::unique_ptr<DataSource> source)
      : source(std::move(source)) {}
  ~ReadAhead() { stop(); }
  ReadAhead(const ReadAhead &) = delete;
  ReadAhead &operator=(const ReadAhead &) = delete;

  struct Chunk {
    const uint8_t *data = nullptr;
    size_t size = 0;
  };

  // Get more data, which is valid until the next call. Empty at the end.
  Chunk next() {
    if (!thread.joinable()) {
      for (auto &buffer : buffers) {
        buffer.data.resize(IO_BUFFER_SIZE);
      }
      thread = std::thread(&ReadAhead::run, this);
    }
    std::unique_lock<std::mutex> lock(mutex);
    if (in_use) {
      in_use = false;
      head = (head + 1) % buffers.size();
      --filled;
      changed.notify_all();
    }
    changed.wait(lock, [this] { return filled > 0 || ended; });
    if (filled == 0) {
      if (unlikely(error != nullptr)) {
        std::rethrow_exception(error);
      }
      return {};
    }
    in_use = true;
    return {buffers[head].data.data(), buffers[head].size};
  }

  // See DataSource::finish()
  void finish() {
    stop();
    if (unlikely(error != nullptr)) {
      std::rethrow_exception(error);
    }
    source->finish();
  }

private:
  struct Buffer {
    std::vector<uint8_t> data;
    size_t size = 0;
  };

  void stop() {
    {
      const std::lock_guard<std::mutex> lock(mutex);
      stopping = true;
    }
    changed.notify_all();
    if (thread.joinable()) {
      thread.join();
    }
  }

  void run() {
    bool more = true;
    for (size_t tail = 0; more; tail = (tail + 1) % buffers.size()) {
      {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock,
                     [this] { return filled < buffers.size() || stopping; });
        if (stopping) {
          return;
        }
      }
      size_t size = 0;
      std::exception_ptr failure;
      try {
        size = source->read(buffers[tail].data.data(), IO_BUFFER_SIZE);
      } catch (...) {
        failure = std::current_exception();
      }
      more = size == IO_BUFFER_SIZE;
      {
        const std::lock_guard<std::mutex> lock(mutex);
        if (size > 0) {
          buffers[tail].size = size;
          ++filled;
        }
        error = failure;
        ended = !more;
      }
      changed.notify_all();
    }
  }

  std::unique_ptr<DataSource> source;
  std::array<Buffer, 4> buffers;
  size_t head = 0;
  size_t filled = 0;
  bool in_use = false;
  bool ended = false;
  bool stopping = false;
  std::exception_ptr error;
  std::mutex mutex;
  std::condition_variable changed;
  std::thread thread;
};

#ifdef HAVE_BROTLI

// Decompresses what it reads from another source
class BrotliSource : public DataSource {
public:
  explicit BrotliSource(std::unique_ptr<DataSource> source)
      : input(std::move(source)),
        state(BrotliDecoderCreateInstance(nullptr, nullptr, nullptr),
              &BrotliDecoderDestroyInstance) {
    if (unlikely(!state)) {
      throw std::bad_alloc();
    }
  }

  size_t read(uint8_t *data, size_t size) override {
    size_t available_out = size;
    while (available_out > 0 && result != BROTLI_DECODER_RESULT_SUCCESS) {
      if (result == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT) {
        const auto chunk = input.next();
        next_in = chunk.data;
        available_in = chunk.size;
        if (unlikely(available_in == 0)) {
          throw std::runtime_error("Brotli data is truncated");
        }
      }
      result = BrotliDecoderDecompressStream(
          state.get(), &available_in, &next_in, &available_out, &data, nullptr);
      if (unlikely(result == BROTLI_DECODER_RESULT_ERROR)) {
        throw std::runtime_error(
            std::string("Brotli data is corrupted: ") +
            BrotliDecoderErrorString(BrotliDecoderGetErrorCode(state.get())));
      }
    }
    return size - available_out;
  }

  void finish() override { input.finish(); }

private:
  ReadAhead input;
  std::unique_ptr<BrotliDecoderState, decltype(&BrotliDecoderDestroyInstance)>
      state;
  size_t available_in = 0;
  const uint8_t *next_in = nullptr;
  BrotliDecoderResult result = BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;
};

#endif // HAVE_BROTLI

// Tell a zip from a transfer list, which starts with a number
bool isZip(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return false; // Don't take anything out of a pipe
  }
  std::array<char, 4> magic{};
  std::ifstream(path, std::ios::binary).read(magic.data(), magic.size());
  return std::string_view(magic.data(), magic.size()) == "PK\3\4";
}

#ifdef HAVE_ZLIB

// What the directory of a zip says about a file in it
struct ZipEntry {
  static constexpr unsigned kStored = 0;
  static constexpr unsigned kDeflated = 8;

  unsigned method = kStored;
  bool encrypted = false;
  uint32_t crc = 0;
  FileSizeT compressed_size = 0;
  FileSizeT size = 0;
  FileSizeT header_offset = 0;
};

// Reads the given size from the current position of a file
class FileSlice : public DataSource {
public:
  FileSlice(std::unique_ptr<InputFile> file, FileSizeT size)
      : file(std::move(file)), left(size) {}

  size_t read(uint8_t *data, size_t size) override {
    size = static_cast<size_t>(std::min(left, static_cast<FileSizeT>(size)));
    if (unlikely(file->read(data, size) != size)) {
      throw std::runtime_error("Zip file is truncated");
    }
    left -= static_cast<FileSizeT>(size);
    return size;
  }

private:
  std::unique_ptr<InputFile> file;
  FileSizeT left;
};

// Reads a file in a zip, and checks it like unzip would
class ZipSource : public DataSource {
public:
  // The input is the data as it is in the zip
  ZipSource(std::unique_ptr<DataSource> data, const ZipEntry &entry,
            std::string name)
      : entry(entry), name(std::move(name)) {
    if (entry.method == ZipEntry::kStored) {
      stored = std::move(data);
    } else {
      deflated = std::make_unique<ReadAhead>(std::move(data));
      // Negative means that there's no zlib header
      if (unlikely(ZLIB(inflateInit2)(&stream, -MAX_WBITS) != Z_OK)) {
        throw std::bad_alloc();
      }
    }
  }
  ~ZipSource() override {
    if (entry.method == ZipEntry::kDeflated) {
      ZLIB(inflateEnd)(&stream);
    }
  }
  ZipSource(const ZipSource &) = delete;
  ZipSource &operator=(const ZipSource &) = delete;

  size_t read(uint8_t *data, size_t size) override {
    const size_t done = entry.method == ZipEntry::kDeflated
                            ? readDeflated(data, size)
                            : stored->read(data, size);
    crc = static_cast<uint32_t>(ZLIB(crc32_z)(crc, data, done));
    total += static_cast<FileSizeT>(done);
    if (unlikely(total > entry.size)) {
      corrupted();
    }
    return done;
  }

  void finish() override {
    // The CRC needs all of it, even if whoever was reading didn't
    std::vector<uint8_t> rest(IO_BUFFER_SIZE);
    while (read(rest.data(), rest.size()) == rest.size()) {
    }
    if (unlikely(total != entry.size || crc != entry.crc)) {
      corrupted();
    }
  }

private:
  [[noreturn]] void corrupted() const {
    throw std::runtime_error(name + " is corrupted in the zip file");
  }

  size_t readDeflated(uint8_t *data, size_t size) {
    stream.next_out = data;
    stream.avail_out = static_cast<uint32_t>(size);
    while (stream.avail_out > 0 && !ended) {
      if (stream.avail_in == 0) {
        const auto chunk = deflated->next();
        stream.next_in = const_cast<uint8_t *>(chunk.data);
        stream.avail_in = static_cast<uint32_t>(chunk.size);
      }
      // Running out of input too early is an error here too, Z_BUF_ERROR
      const int ret = ZLIB(inflate)(&stream, Z_NO_FLUSH);
      if (unlikely(ret != Z_OK && ret != Z_STREAM_END)) {
        corrupted();
      }
      ended = ret == Z_STREAM_END;
    }
    return size - stream.avail_out;
  }

  // Only one of them is set
  std::unique_ptr<DataSource> stored;
  std::unique_ptr<ReadAhead> deflated;
  ZipEntry entry;
  std::string name;
  FileSizeT total = 0;
  uint32_t crc = 0;
  ZlibStream stream{};
  bool ended = false;
};

// Gives access to the files in a zip without extracting them
class ZipArchive {
public:
  explicit ZipArchive(const std::filesystem::path &path)
      : path(path),
        file_size(static_cast<FileSizeT>(std::filesystem::file_size(path))) {
    readDirectory();
  }

  [[nodiscard]] const std::filesystem::path &location() const noexcept {
    return path;
  }

  [[nodiscard]] const std::map<std::string, ZipEntry> &files() const noexcept {
    return entries;
  }

  [[nodiscard]] const ZipEntry &find(const std::string &name) const {
    const auto it = entries.find(name);
    if (unlikely(it == entries.end())) {
      throw std::runtime_error("No " + name + " in " + path.string());
    }
    return it->second;
  }

  // Every source opens the zip by itself, so they can be used in parallel
  std::unique_ptr<DataSource> open(const std::string &name) const {
    constexpr FileSizeT kHeaderSize = 30;
    const ZipEntry &entry = find(name);

    if (unlikely(entry.encrypted)) {
      throw std::runtime_error(name + " is encrypted in the zip file");
    }
    if (unlikely(entry.method != ZipEntry::kStored &&
                 entry.method != ZipEntry::kDeflated)) {
      throw std::runtime_error(name + " has an unsupported zip compression: " +
                               std::to_string(entry.method));
    }
    // The name and extra field here can differ from the ones in the directory
    auto file = std::make_unique<InputFile>(path);
    const Bytes header = readAt(*file, entry.header_offset, kHeaderSize);
    const FileSizeT data = entry.header_offset + kHeaderSize +
                           length(header, 26, 2) + length(header, 28, 2);
    if (unlikely(number(header, 0, 4) != 0x04034b50 || data > file_size ||
                 entry.compressed_size > file_size - data)) {
      corrupted();
    }
    file->seek(data);
    return std::make_unique<ZipSource>(
        std::make_unique<FileSlice>(std::move(file), entry.compressed_size),
        entry, name);
  }

  // Get a whole file at once, for small ones
  [[nodiscard]] std::string readText(const std::string &name) const {
    constexpr FileSizeT kMaxSize = 64 * 1024 * 1024;
    const FileSizeT size = find(name).size;
    if (unlikely(size > kMaxSize)) {
      throw std::runtime_error(name + " is too big");
    }
    std::string text(static_cast<size_t>(size), '\0');
    const auto source = open(name);
    source->read(reinterpret_cast<uint8_t *>(text.data()), text.size());
    source->finish();
    return text;
  }

private:
  using Bytes = std::vector<uint8_t>;

  [[noreturn]] void corrupted() const {
    throw std::runtime_error("Zip file is truncated or corrupted: " +
                             path.string());
  }

  // Get a little endian number out of a header
  [[nodiscard]] uint64_t number(const Bytes &data, size_t offset,
                                size_t size) const {
    if (unlikely(offset > data.size() || size > data.size() - offset)) {
      corrupted();
    }
    uint64_t value = 0;
    for (size_t i = size; i > 0; --i) {
      value = value << 8 | data[offset + i - 1];
    }
    return value;
  }

  // Same, for sizes and offsets. The limit keeps sums of them from overflowing.
  [[nodiscard]] FileSizeT length(const Bytes &data, size_t offset,
                                 size_t size) const {
    constexpr FileSizeT kLimit = std::numeric_limits<FileSizeT>::max() / 4;
    const uint64_t value = number(data, offset, size);
    if (unlikely(value > static_cast<uint64_t>(kLimit))) {
      corrupted();
    }
    return static_cast<FileSizeT>(value);
  }

  [[nodiscard]] Bytes readAt(InputFile &file, FileSizeT offset,
                             FileSizeT size) const {
    if (unlikely(offset > file_size || size > file_size - offset)) {
      corrupted();
    }
    Bytes data(static_cast<size_t>(size));
    file.seek(offset);
    if (unlikely(file.read(data.data(), data.size()) != data.size())) {
      corrupted();
    }
    return data;
  }

  void readDirectory() {
    constexpr FileSizeT kEndSize = 22;
    constexpr FileSizeT kMaxComment = 0xFFFF;
    constexpr FileSizeT kLocator64Size = 20;
    constexpr FileSizeT kEnd64Size = 56;
    InputFile file(path);

    // The end record is followed by a comment, which is where the signature of
    // an OTA package is. So look for it from the back.
    const FileSizeT tail_size = std::min(file_size, kEndSize + kMaxComment);
    const Bytes tail = readAt(file, file_size - tail_size, tail_size);
    FileSizeT end = tail_size - kEndSize;
    while (end >= 0 &&
           (number(tail, end, 4) != 0x06054b50 ||
            length(tail, end + 20, 2) != tail_size - end - kEndSize)) {
      --end;
    }
    if (unlikely(end < 0)) {
      corrupted();
    }
    uint64_t count = number(tail, end + 10, 2);
    FileSizeT size = length(tail, end + 12, 4);
    FileSizeT offset = length(tail, end + 16, 4);

    // Past 4 GiB or 65535 files, the real values are in a zip64 record
    const FileSizeT locator = file_size - tail_size + end - kLocator64Size;
    if (locator >= 0 &&
        (count == 0xFFFF || size == 0xFFFFFFFF || offset == 0xFFFFFFFF)) {
      const Bytes locator64 = readAt(file, locator, kLocator64Size);
      if (number(locator64, 0, 4) == 0x07064b50) {
        const Bytes end64 = readAt(file, length(locator64, 8, 8), kEnd64Size);
        if (unlikely(number(end64, 0, 4) != 0x06064b50)) {
          corrupted();
        }
        count = number(end64, 32, 8);
        size = length(end64, 40, 8);
        offset = length(end64, 48, 8);
      }
    }

    const Bytes directory = readAt(file, offset, size);
    size_t pos = 0;
    for (uint64_t i = 0; i < count; ++i) {
      pos = readEntry(directory, pos);
    }
  }

  // Returns the position of the next entry
  size_t readEntry(const Bytes &directory, size_t pos) {
    constexpr size_t kHeaderSize = 46;
    if (unlikely(number(directory, pos, 4) != 0x02014b50)) {
      corrupted();
    }
    ZipEntry entry;
    entry.encrypted = (number(directory, pos + 8, 2) & 1) != 0;
    entry.method = static_cast<unsigned>(number(directory, pos + 10, 2));
    entry.crc = static_cast<uint32_t>(number(directory, pos + 16, 4));
    entry.compressed_size = length(directory, pos + 20, 4);
    entry.size = length(directory, pos + 24, 4);
    entry.header_offset = length(directory, pos + 42, 4);

    const size_t name = pos + kHeaderSize;
    size_t extra = name + number(directory, pos + 28, 2);
    const size_t extra_end = extra + number(directory, pos + 30, 2);
    const size_t next = extra_end + number(directory, pos + 32, 2);
    if (unlikely(next > directory.size())) {
      corrupted();
    }
    std::string file_name(directory.begin() + name, directory.begin() + extra);

    while (extra_end - extra >= 4) {
      const uint64_t id = number(directory, extra, 2);
      size_t field = extra + 4;
      extra = field + number(directory, extra + 2, 2);
      if (unlikely(extra > extra_end)) {
        corrupted();
      }
      if (id != 0x0001) {
        continue;
      }
      // zip64: only has the values which didn't fit above, in this order
      for (FileSizeT *value :
           {&entry.size, &entry.compressed_size, &entry.header_offset}) {
        if (*value == 0xFFFFFFFF) {
          *value = length(directory, field, 8);
          field += 8;
        }
      }
    }
    entries.insert_or_assign(std::move(file_name), entry);
    return next;
  }

  std::filesystem::path path;
  FileSizeT file_size;
  std::map<std::string, ZipEntry> entries;
};

#endif // HAVE_ZLIB

// The same check as what the brotli executable does
bool isBrotli(const std::filesystem::path &path) {
  return path.extension() == ".br";
}

// Catch a wrong or truncated file before touching the output. There is no size
// for something like a pipe, where reading it will tell.
void checkNewDataSize(const std::filesystem::path &path,
                      std::optional<FileSizeT> actual,
                      const std::vector<TransferList::ByteSegments> &ranges) {
  if (isBrotli(path)) {
#ifdef HAVE_BROTLI
    return; // The size is only known after decompressing
#else
    throw std::runtime_error("Built without brotli, decompress it first: " +
                             path.string());
#endif
  }
  if (!actual) {
    return;
  }
  FileSizeT expected = 0;
  for (const auto &range : ranges) {
    expected += range.size() * BLOCK_SIZE;
  }
  if (unlikely(*actual < expected)) {
    throw std::runtime_error("New data file is truncated: " + path.string() +
                             " has " + std::to_string(*actual) + " of " +
                             std::to_string(expected) + " bytes");
  }
  if (unlikely(*actual > expected)) {
    std::cerr << "Warning: Ignoring " << *actual - expected
              << " extra bytes in " << path
              << ". Is this the right transfer list?" << std::endl;
  }
}

[[noreturn]] void usage(const char *exe) {
  std::cout << "Usage: " << exe
            << " <transfer_list> <system_new_file> <system_img>" << std::endl;
  std::cout << "    <transfer_list>: transfer list file" << std::endl;
  std::cout << "    <system_new_file>: system new dat file ";
#ifdef HAVE_BROTLI
  std::cout << "(Can support brotli compressed)";
#endif
  std::cout << std::endl;
  std::cout << "    <system_img>: output system image" << std::endl;
  std::cout << "If you are lazy, then just provide directory and filename, I "
               "will try to auto detect them."
            << std::endl;
  std::cout << "Or only the directory to convert every partition in it, or "
               "several names like system,vendor,product."
            << std::endl;
#ifdef HAVE_ZLIB
  std::cout << "All of these take a ROM zip instead of the directory as well, "
               "no need to extract it."
            << std::endl;
#endif
  exit(EXIT_SUCCESS);
}

// A transfer list and data file pair, and the image to make from them
class Partition {
public:
  Partition(std::filesystem::path transfer_list_file,
            std::filesystem::path new_dat_file,
            std::filesystem::path output_img)
      : transfer_list_file(std::move(transfer_list_file)),
        new_dat_file(std::move(new_dat_file)),
        output_img(std::move(output_img)) {}

  // Guess the file names from the directory and the partition name
  Partition(const std::filesystem::path &directory, const std::string &name)
      : Partition(directory / (name + ".transfer.list"),
                  directory / (name + ".new.dat"),
                  directory / (name + ".img")) {
    if (!std::filesystem::exists(new_dat_file)) {
      new_dat_file += ".br";
    }
  }

#ifdef HAVE_ZLIB
  // Same, but inside a zip. The image goes next to the zip.
  Partition(std::shared_ptr<const ZipArchive> archive, const std::string &name)
      : Partition(name + ".transfer.list", name + ".new.dat",
                  archive->location().parent_path() / (name + ".img")) {
    zip = std::move(archive);
    if (zip->files().count(new_dat_file.string()) == 0) {
      new_dat_file += ".br";
    }
  }
#endif

  // Check whatever can be checked without writing anything
  void prepare() {
    TransferList transfer_list;
    TextFile text = openTransferList();
    transfer_list.parse(text);
    ranges = transfer_list.newRanges();
    image_size = transfer_list.max() * BLOCK_SIZE;
    checkNewDataSize(new_dat_file, newDataSize(), ranges);
    std::cout << "New file size: " << image_size << " bytes" << std::endl;
  }

  void convert() const {
    std::unique_ptr<DataSource> input = openNewData();
#ifdef HAVE_BROTLI
    if (isBrotli(new_dat_file)) {
      input = std::make_unique<BrotliSource>(std::move(input));
    }
#endif
    OutputImage image(output_img, image_size);
    try {
      if (auto *file = dynamic_cast<InputFile *>(input.get())) {
        copyRanges(*file, image, ranges);
      } else {
        streamRanges(*input, image, ranges);
      }
      image.close();
    } catch (...) {
      image.discard();
      throw;
    }
  }

  void setOutput(const std::filesystem::path &path) { output_img = path; }
  [[nodiscard]] const std::filesystem::path &output() const noexcept {
    return output_img;
  }

private:
  [[nodiscard]] TextFile openTransferList() const {
#ifdef HAVE_ZLIB
    if (zip) {
      return {std::make_unique<std::istringstream>(
                  zip->readText(transfer_list_file.string())),
              transfer_list_file};
    }
#endif
    return TextFile(transfer_list_file);
  }

  [[nodiscard]] std::unique_ptr<DataSource> openNewData() const {
#ifdef HAVE_ZLIB
    if (zip) {
      return zip->open(new_dat_file.string());
    }
#endif
    return std::make_unique<InputFile>(new_dat_file);
  }

  [[nodiscard]] std::optional<FileSizeT> newDataSize() const {
#ifdef HAVE_ZLIB
    if (zip) {
      // Also find out now if it can't be read
      zip->open(new_dat_file.string());
      return zip->find(new_dat_file.string()).size;
    }
#endif
    if (unlikely(!std::filesystem::exists(new_dat_file))) {
      throw IOException(new_dat_file, "find");
    }
    if (!std::filesystem::is_regular_file(new_dat_file)) {
      return std::nullopt;
    }
    return static_cast<FileSizeT>(std::filesystem::file_size(new_dat_file));
  }

#ifdef HAVE_ZLIB
  // If set, the first two are names in it
  std::shared_ptr<const ZipArchive> zip;
#endif
  std::filesystem::path transfer_list_file, new_dat_file, output_img;
  std::vector<TransferList::ByteSegments> ranges;
  FileSizeT image_size = 0;
};

// The name becomes a part of the output path, and a zip can have anything in
// it. Control characters include NUL, which would cut the path short.
bool isSafeName(const std::string &name) {
  return std::none_of(name.begin(), name.end(), [](unsigned char c) {
    return c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':';
  });
}

// Names of the partitions which have a transfer list among the files
std::set<std::string> findPartitions(const std::vector<std::string> &files) {
  constexpr std::string_view kSuffix = ".transfer.list";
  std::set<std::string> names;
  for (const auto &file : files) {
    if (file.size() > kSuffix.size() &&
        file.compare(file.size() - kSuffix.size(), kSuffix.size(), kSuffix) ==
            0 &&
        isSafeName(file)) {
      names.emplace(file.substr(0, file.size() - kSuffix.size()));
    }
  }
  return names;
}

std::vector<Partition> parseArguments(int argc, const char *argv[]) {
  std::vector<Partition> partitions;
  std::error_code ec;

  if (argc < 2 || argc > 4) {
    usage(argv[0]);
  }

  const std::filesystem::path input = argv[1];
  const bool is_zip = isZip(input);

  // Scheme 1. The user provides all files
  if (!is_zip && argc > 2 && std::filesystem::is_regular_file(input, ec)) {
    partitions.emplace_back(argv[1], argv[2],
                            argc == 4 ? argv[3] : DEFAULT_OUTPUT);
  }

  // Scheme 2. The user provides a directory or a zip, and maybe partition names
  else if (is_zip || std::filesystem::is_directory(input, ec)) {
    std::vector<std::string> files;
#ifdef HAVE_ZLIB
    std::shared_ptr<const ZipArchive> zip;
    if (is_zip) {
      zip = std::make_shared<const ZipArchive>(input);
      for (const auto &file : zip->files()) {
        files.emplace_back(file.first);
      }
    }
#else
    if (is_zip) {
      throw std::runtime_error("Built without zlib, extract it first: " +
                               input.string());
    }
#endif
    std::set<std::string> names;
    if (argc == 2) {
      if (!is_zip) {
        for (const auto &file : std::filesystem::directory_iterator(input)) {
          files.emplace_back(file.path().filename().string());
        }
      }
      names = findPartitions(files);
      if (names.empty()) {
        throw std::runtime_error("No transfer list found in " + input.string());
      }
    } else {
      const auto list = split(argv[2], ',');
      names.insert(list.begin(), list.end());
    }
    if (names.empty()) {
      usage(argv[0]);
    }
    for (const auto &name : names) {
#ifdef HAVE_ZLIB
      if (is_zip) {
        partitions.emplace_back(zip, name);
        continue;
      }
#endif
      partitions.emplace_back(input, name);
    }
    if (argc == 4) {
      // One output can't hold several images
      if (partitions.size() != 1) {
        usage(argv[0]);
      }
      partitions.front().setOutput(argv[3]);
    }
  }

  // Else, invalid arguments
  else {
    usage(argv[0]);
  }
  return partitions;
}

// Returns false if the user wants to keep any of the existing images
bool confirmOverwrite(const std::vector<Partition> &partitions) {
  std::vector<std::filesystem::path> existing;
  std::error_code ec;

  for (const auto &partition : partitions) {
    if (!std::filesystem::exists(partition.output(), ec)) {
      continue;
    }
    std::cerr << "Error: The output file " << partition.output()
              << " already exists." << std::endl;

    std::cout << "Do you want to overwrite it? (y/N): ";
    std::string answer;
    std::cin >> answer;
    if (answer != "y" && answer != "Y") {
      std::cerr << "Aborting..." << std::endl;
      return false;
    }
    existing.emplace_back(partition.output());
  }

  // Only remove them once everything has been answered
  for (const auto &path : existing) {
    std::filesystem::remove(path, ec);
    if (ec) {
      std::cerr << "Error: Could not remove file " << path << ": "
                << ec.message() << std::endl;
      return false;
    }
  }
  return true;
}

int main(int argc, const char *argv[]) {
  std::vector<Partition> partitions;

  try {
    partitions = parseArguments(argc, argv);
    for (auto &partition : partitions) {
      partition.prepare();
    }
  } catch (const std::exception &e) {
    std::cerr << "Error: " << e.what() << std::endl;
    return EXIT_FAILURE;
  }

  if (!confirmOverwrite(partitions)) {
    return EXIT_FAILURE;
  }

  // A brotli stream can only be decoded by one thread, but every partition has
  // its own.
  std::vector<std::future<void>> jobs;
  for (const auto &partition : partitions) {
    jobs.emplace_back(
        std::async(std::launch::async, &Partition::convert, &partition));
  }

  int status = EXIT_SUCCESS;
  for (size_t i = 0; i < jobs.size(); ++i) {
    try {
      jobs[i].get();
      std::cout << "Done! Output image: " << partitions[i].output()
                << std::endl;
    } catch (const std::exception &e) {
      std::cerr << "Error: " << partitions[i].output() << ": " << e.what()
                << std::endl;
      status = EXIT_FAILURE;
    }
  }
  return status;
}
