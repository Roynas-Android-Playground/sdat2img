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
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef HAVE_BROTLI
#include <brotli/decode.h>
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
  // parser taking a transfer list file path.
  void parse(const std::filesystem::path &transfer_list_file);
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
  std::ifstream file;
  int line_num{};
  std::filesystem::path path;

public:
  explicit TextFile(const std::filesystem::path &path)
      : file(path), path(path) {
    if (unlikely(!file.is_open())) {
      throw IOException(path, "open");
    }
  }

  template <typename T = std::string> bool takeOneLine(T *out) {
    std::string line;
    std::stringstream stream;
    if (unlikely(!getline(file, line))) {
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
    if (likely(getline(file, line))) {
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

void TransferList::parse(const std::filesystem::path &transfer_list_file) {
  std::string line;
  std::vector<FileSizeT> nums;
  TextFile transfer_list(transfer_list_file);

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

#ifdef HAS_POSIX_IO

// Sequential reader for the new data file
class InputFile {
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
  ~InputFile() { close(fd); }
  InputFile(const InputFile &) = delete;
  InputFile &operator=(const InputFile &) = delete;

  // Returns less than size only at the end of file
  size_t read(uint8_t *data, size_t size) {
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
  FileSizeT copyFrom(InputFile &input, FileSizeT offset, FileSizeT size) {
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

class InputFile {
public:
  explicit InputFile(const std::filesystem::path &path)
      : path(path), file(path, std::ios::binary) {
    if (unlikely(!file)) {
      throw IOException(path, "open");
    }
  }

  size_t read(uint8_t *data, size_t size) {
    file.read(reinterpret_cast<char *>(data),
              static_cast<std::streamsize>(size));
    if (unlikely(file.bad())) {
      throw IOException(path, "read");
    }
    return static_cast<size_t>(file.gcount());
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

// Fill the ranges from an uncompressed new data file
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

// Catch a wrong or truncated file before touching the output
void checkNewDataSize(const std::filesystem::path &path,
                      const std::vector<TransferList::ByteSegments> &ranges) {
  if (!std::filesystem::is_regular_file(path)) {
    return; // A pipe, or missing. Reading it will tell
  }
  const auto actual = static_cast<FileSizeT>(std::filesystem::file_size(path));
  FileSizeT expected = 0;
  for (const auto &range : ranges) {
    expected += range.size() * BLOCK_SIZE;
  }
  if (unlikely(actual < expected)) {
    throw std::runtime_error("New data file is truncated: " + path.string() +
                             " has " + std::to_string(actual) + " of " +
                             std::to_string(expected) + " bytes");
  }
  if (unlikely(actual > expected)) {
    std::cerr << "Warning: Ignoring " << actual - expected << " extra bytes in "
              << path << ". Is this the right transfer list?" << std::endl;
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
  exit(EXIT_SUCCESS);
}

#ifdef HAVE_BROTLI

class BrotliManager {
public:
  BrotliManager(const std::filesystem::path &input_file)
      : file_path(input_file) {}

  bool isValidBrotli() const {
    // TODO: Check actual, for now we are doing the same as the brotli
    // executable does Checking the br file extension.
    return file_path.filename().extension() == ".br";
  }
  bool decompress(const std::filesystem::path &output_file) const {
    // Open the input file in binary mode
    std::ifstream file(file_path, std::ios::binary | std::ios::ate);

    if (unlikely(!file.is_open())) {
      std::cerr << "Error opening input file: " << file_path << std::endl;
      return false;
    }

    // Get the size of the file and read the content
    std::ifstream::pos_type file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> compressed_data(file_size);
    file.read(reinterpret_cast<char *>(compressed_data.data()), file_size);

    if (unlikely(!file)) {
      std::cerr << "Error reading input file: " << file_path << std::endl;
      return false;
    }

    // Initialize the Brotli decoder
    BrotliDecoderState *state =
        BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
    if (unlikely(!state)) {
      std::cerr << "Error creating Brotli decoder state." << std::endl;
      return false;
    }

    // Prepare output file
    std::ofstream output(output_file, std::ios::binary);
    if (unlikely(!output.is_open())) {
      std::cerr << "Error opening output file: " << output_file << std::endl;
      BrotliDecoderDestroyInstance(state);
      return false;
    }

    // Decompression buffer
    const size_t kBufferSize = 4096;
    std::vector<uint8_t> output_buffer(kBufferSize);

    size_t input_pos = 0;
    size_t available_out = kBufferSize;
    uint8_t *output_ptr = output_buffer.data();

    // Decompress the data
    BrotliDecoderResult result = BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;

    while (result != BROTLI_DECODER_RESULT_SUCCESS &&
           result != BROTLI_DECODER_RESULT_ERROR) {
      size_t available_in = compressed_data.size() - input_pos;
      const uint8_t *next_in = compressed_data.data() + input_pos;
      result = BrotliDecoderDecompressStream(
          state, &available_in, &next_in, &available_out, &output_ptr, nullptr);

      // Write the decompressed data to the output file
      if (output_ptr != output_buffer.data()) {
        output.write(reinterpret_cast<char *>(output_buffer.data()),
                     kBufferSize - available_out);
        available_out = kBufferSize;
        output_ptr = output_buffer.data();
      }

      // Move the input position
      input_pos += (compressed_data.size() - available_in - input_pos);
    }

    // Final check for success
    if (result == BROTLI_DECODER_RESULT_SUCCESS) {
      std::cout << "Decompression successful." << std::endl;
    } else {
      std::cerr << "Decompression failed with error code: "
                << BrotliDecoderGetErrorCode(state) << std::endl;
    }

    // Clean up
    BrotliDecoderDestroyInstance(state);
    return result == BROTLI_DECODER_RESULT_SUCCESS;
  }

private:
  std::filesystem::path file_path;
};

#endif

int main(int argc, const char *argv[]) {
  std::filesystem::path transfer_list_file, new_dat_file, output_img;
  std::error_code ec;

  if (argc != 4 && argc != 3) {
    usage(argv[0]);
  }

  // Scheme 1. The user provides all files
  if (std::filesystem::is_regular_file(argv[1], ec)) {
    transfer_list_file = argv[1];
    new_dat_file = argv[2];
    if (argc == 3) {
      output_img = DEFAULT_OUTPUT;
    } else {
      output_img = argv[3];
    }
  }

  // Scheme 2. The user provides a directory and filename
  else if (const std::filesystem::path dirObj = argv[1];
           std::filesystem::is_directory(dirObj)) {
    const std::string commonPrefix = argv[2];
    transfer_list_file = dirObj / (commonPrefix + ".transfer.list");
    new_dat_file = dirObj / (commonPrefix + ".new.dat");
    if (!std::filesystem::exists(new_dat_file)) {
      new_dat_file = dirObj / (commonPrefix + ".new.dat.br");
    }
    if (argc == 3) {
      output_img = dirObj / (commonPrefix + ".img");
    } else {
      output_img = argv[3];
    }
  }

  // Else, invalid arguments
  else {
    usage(argv[0]);
  }

#ifdef HAVE_BROTLI
  BrotliManager brotli_manager(new_dat_file);
  if (!brotli_manager.isValidBrotli()) {
    std::cerr << "Warning: The input file " << new_dat_file
              << " is not a valid Brotli-compressed file." << std::endl;
  } else {
    std::cout << "Decompressing Brotli-compressed file to "
              << new_dat_file.replace_extension() << " ... ";
    // Remove the excepted .br suffix
    if (!brotli_manager.decompress(new_dat_file)) {
      return EXIT_FAILURE;
    }
  }
#endif

  TransferList tlist;
  std::vector<TransferList::ByteSegments> ranges;

  try {
    tlist.parse(transfer_list_file);
    ranges = tlist.newRanges();
    checkNewDataSize(new_dat_file, ranges);
  } catch (const std::exception &e) {
    std::cerr << "Error: " << e.what() << std::endl;
    return EXIT_FAILURE;
  }

  if (std::filesystem::exists(output_img, ec)) {
    std::cerr << "Error: The output file " << output_img << " already exists."
              << std::endl;

    std::cout << "Do you want to overwrite it? (y/N): ";
    std::string answer;
    std::cin >> answer;
    if (answer != "y" && answer != "Y") {
      std::cerr << "Aborting..." << std::endl;
      return EXIT_FAILURE;
    } else {
      std::filesystem::remove(output_img, ec);
      if (ec) {
        std::cerr << "Error: Could not remove file " << output_img << ": "
                  << ec.message() << std::endl;
        return EXIT_FAILURE;
      }
    }
  }

  // Calculate total number of blocks
  const FileSizeT max_file_size = tlist.max() * BLOCK_SIZE;
  std::cout << "New file size: " << max_file_size << " bytes" << std::endl;

  try {
    InputFile input(new_dat_file);
    OutputImage image(output_img, max_file_size);
    try {
      copyRanges(input, image, ranges);
      image.close();
    } catch (...) {
      image.discard();
      throw;
    }
  } catch (const std::exception &e) {
    std::cerr << "Error: " << e.what() << std::endl;
    return EXIT_FAILURE;
  }
  std::cout << "Done! Output image: " << output_img << std::endl;

  return 0;
}
