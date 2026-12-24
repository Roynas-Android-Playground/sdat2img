# sdat2img
Convert sparse Android data image (.dat) into filesystem ext4 image (.img)

This is a C++ equivalent of the original sdat2img tool, which was originally written in Python by xpirt, luxi78, and howellzhu.

## Requirements
This project uses `libbrotli` to enable inline brotli decompression. Please ensure that `libbrotli-dev` is installed on your system to build the project (Recommended).

`zlib` is needed to read ROM zips directly. Likewise, install `zlib1g-dev` for that.

`zlib-ng` is used instead if it's installed (`zlib-ng` on Arch, `mingw-w64-ucrt-x86_64-zlib-ng` on MSYS2). It makes ROMs with a plain `.new.dat` about twice as fast to convert. If your system doesn't package it, let CMake download and build it:
```
cmake -DFETCH_ZLIB_NG=ON ..
```

## Build
Quite straightforward as it uses CMake.

## Usage
```
./sdat2img <transfer_list> <system_new_file> [system_img]
```
- `<transfer_list>` = input, system.transfer.list from rom zip
- `<system_new_file>` = input, system.new.dat from rom zip
- `[system_img]` = output ext4 raw image file

Or for lazy people:
```
./sdat2img <directory/to/extracted> <partition_name> [out_filename.img]
```
- `<directory/to/extracted>` = if you extract ROM zip to a folder, point to the directory
- `<partition_name>` = Like system, vendor, etc...
- `[out_filename.img]` = Optional output path of ext4 RAW image

The program guesses the file names from the supplied directory and acts same as the first usage.

Or for even lazier people, every partition at once:
```
./sdat2img <directory/to/extracted> [partition_name,partition_name,...]
```
Each partition gets its own thread, and is written to `<directory/to/extracted>/<partition_name>.img`. Without names, it converts every `*.transfer.list` it finds.

And there's no need to extract the ROM zip. Give it in place of the directory:
```
./sdat2img <rom.zip> [partition_name,partition_name,...]
./sdat2img <rom.zip> <partition_name> <out_filename.img>
```
The images are written next to the zip, unless an output path is given. What it reads is checked against the CRCs in the zip, same as `unzip`.

## Example
This is a simple example on a Linux system: 
```
~$ ./sdat2img vendor.transfer.list vendor.new.dat vendor.img
```

- OR

```
~$ ./sdat2img LineageExtracted/ system
```
Where LineageExtracted/ contains `system.new.dat(.br)` `system.transfer.list` and it would output to LineageExtracted/system.img (as inferred)

- OR

```
~$ ./sdat2img LineageExtracted/ system,vendor,product
```

- OR

```
~$ ./sdat2img lineage.zip
```

## Performance and comparison with Python implementation
- Python: 143 lines
- C++: 1592 lines

Tested with a real ROM, DerpFest 16.2 (Android 16) for the Galaxy A30. Its `system` is a 2.1 GB `.new.dat.br`, or a 4.6 GB `.new.dat` after decompressing. Median of 3 runs, in a 4 vCPU Linux VM on a Ryzen 7 9800X3D.

### ROM zip to system.img

| | Python | C++ |
|---|---|---|
| `unzip` | 5.9s | - |
| `brotli -d` | 9.1s | - |
| `sdat2img` | 4.9s | 8.9s |
| **Total** | **19.9s** | **8.9s (Around x2.2 faster)** |

The C++ version needs no space for the extracted files either.

### system.new.dat to system.img

C++ (Around x1.5 faster, the rest is the disk):
```
real    0m3.224s
user    0m0.004s
sys     0m1.591s
```

Python:
```
real    0m4.878s
user    0m0.597s
sys     0m2.289s
```

On btrfs and XFS, the C++ version shares the blocks of the `.new.dat` instead of copying them. With a 1.2 GiB `.new.dat` on another machine:

| | Python | C++ |
|---|---|---|
| btrfs | 1.05s | 0.004s |
| XFS | 0.86s | 0.008s |

![image](https://github.com/user-attachments/assets/8d60e29c-6195-44a4-9bca-0e546041dc5b)

