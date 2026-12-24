# sdat2img
Convert sparse Android data image (.dat) into filesystem ext4 image (.img)

This is a Rust equivalent of the original sdat2img tool, which was originally written in Python by xpirt, luxi78, and howellzhu.

## Requirements
None for now

## Build
Quite straightforward as it uses cargo.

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

## Example
This is a simple example on a Linux system: 
```
~$ ./sdat2img vendor.transfer.list vendor.new.dat vendor.img
```

- OR

```
~$ ./sdat2img LineageExtracted/ system
```
Where LineageExtracted/ contains `system.new.dat` `system.transfer.list` and it would output to LineageExtracted/system.img (as inferred)

## Performance
**NO ONE BEATS C++.** 🏎️ The best you can get is a tie, because both just let the kernel do the work:

| 1.2 GiB `.new.dat` | Rust | C++ |
|---|---|---|
| ext4 | 0.34s | 0.33s |
| btrfs | 0.004s | 0.005s |
| XFS | 0.015s | 0.007s |

(Yes, btrfs. One millisecond is noise, it doesn't count.)

The [C++ version](https://github.com/Roynas-Android-Playground/sdat2img/tree/cpp) also takes `.new.dat.br` and ROM zips directly.
