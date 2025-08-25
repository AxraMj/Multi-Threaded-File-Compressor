# Multi-Threaded File Compressor (Windows, C++)

A Windows C++ multithreaded file compressor that splits a large input into N chunks, compresses each chunk in parallel with Run-Length Encoding (RLE) using the Windows API (`CreateThread`, `WaitForSingleObject`), synchronizes logging with a `CRITICAL_SECTION`, merges boundary runs, and writes a compact RLE stream while reporting execution time and compression ratio.

## Features
- Parallel chunked compression with Windows threads
- Per-thread start/end logging and error handling
- Safe merge across chunk boundaries
- Timing and compression ratio output

## Requirements
- Windows 10 or newer (x64)
- MSYS2 UCRT64 with mingw-w64 GCC (g++)
  - Install MSYS2: see [MSYS2 Getting Started](https://www.msys2.org/)
  - In the “MSYS2 UCRT64” shell:
    ```bash
    pacman -Syu
    pacman -S --needed mingw-w64-ucrt-x86_64-toolchain
    ```

## Build
Open the “MSYS2 UCRT64” shell and run from the project folder:
```bash
cd '/e/Multi-Threaded File Compressor'
g++ multithreaded_compressor.cpp -o compressor.exe -O2
# Optional (if supported):
# g++ multithreaded_compressor.cpp -o compressor.exe -static -O2
```

If you added `C:\msys64\ucrt64\bin` to your PATH, you can also build from PowerShell:
```powershell
cd "E:\Multi-Threaded File Compressor"
g++ "multithreaded_compressor.cpp" -o "compressor.exe" -O2
```

## Run
Syntax:
```bash
./compressor.exe <input_file> <output_file> <num_threads>
```
Example (4 threads):
```bash
./compressor.exe "bigfile.txt" "output.rle" 4
```
PowerShell:
```powershell
.\compressor.exe "bigfile.txt" "output.rle" 4
```

The program prints per-thread logs, total time, and compression ratio.

## Output Format (RLE)
The output is a simple stream of runs:
- 1 byte: value (0–255)
- 4 bytes: count (little-endian, uint32)

Repeated for all runs in order.

## Notes
- RLE compresses data with long repeated bytes (e.g., zero-filled regions, solid-color bitmaps). Random data may expand.
- The program handles large files by splitting into approximately equal chunks, merges runs that cross chunk boundaries, and guards shared logging with a critical section.

## Quick Test
Create a 10 MB sample file in MSYS2 and run:
```bash
yes A | head -c 10M > bigfile.txt
./compressor.exe bigfile.txt output.rle 4
```

To see strong compression (single repeated byte):
```bash
python - << 'PY'
import sys; sys.stdout.buffer.write(b'\x00' * 10_485_760)
PY
./compressor.exe bigfile.txt output.rle 4
```

## Troubleshooting
- "g++ not found": ensure MSYS2 UCRT64 environment and install the toolchain (`pacman -S --needed mingw-w64-ucrt-x86_64-toolchain`).
- Static linking errors: drop `-static` and build without it.
- Input file not found: check the path and quote filenames that contain spaces.
