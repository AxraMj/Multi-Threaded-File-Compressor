#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <vector>
#include <string>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <chrono>

struct RLERun {
    uint8_t value;
    uint32_t count;
};

struct ThreadParams {
    int threadIndex;
    std::string inputFilename;
    uint64_t startOffset;
    uint64_t length;
    std::vector<std::vector<RLERun>>* perThreadRuns; // shared container sized to numThreads
    CRITICAL_SECTION* logLock; // for synchronized logging
    LONG* anyError; // shared flag; set to non-zero on error
};

static void log_synchronized(CRITICAL_SECTION* lock, const char* fmt, ...) {
    EnterCriticalSection(lock);
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
    LeaveCriticalSection(lock);
}

static bool read_file_chunk(const std::string& filename, uint64_t start, uint64_t length, std::vector<uint8_t>& outBuffer) {
    outBuffer.clear();
    if (length == 0) return true;
    std::ifstream in(filename, std::ios::binary);
    if (!in) return false;
    in.seekg(static_cast<std::streamoff>(start), std::ios::beg);
    if (!in) return false;
    outBuffer.resize(static_cast<size_t>(length));
    in.read(reinterpret_cast<char*>(outBuffer.data()), static_cast<std::streamsize>(length));
    return static_cast<uint64_t>(in.gcount()) == length;
}

static void rle_compress_buffer(const std::vector<uint8_t>& input, std::vector<RLERun>& runs) {
    runs.clear();
    if (input.empty()) return;
    uint8_t current = input[0];
    uint32_t count = 1;
    for (size_t i = 1; i < input.size(); ++i) {
        if (input[i] == current && count < 0xFFFFFFFFu) {
            ++count;
        } else {
            runs.push_back({ current, count });
            current = input[i];
            count = 1;
        }
    }
    runs.push_back({ current, count });
}

DWORD WINAPI WorkerThreadProc(LPVOID lpParam) {
    ThreadParams* params = reinterpret_cast<ThreadParams*>(lpParam);
    const int idx = params->threadIndex;
    const uint64_t start = params->startOffset;
    const uint64_t length = params->length;

    log_synchronized(params->logLock, "[Thread %d] Start: offset=%llu, length=%llu", idx,
        static_cast<unsigned long long>(start), static_cast<unsigned long long>(length));

    std::vector<uint8_t> buffer;
    if (!read_file_chunk(params->inputFilename, start, length, buffer)) {
        log_synchronized(params->logLock, "[Thread %d] ERROR: Failed to read chunk.", idx);
        InterlockedExchange(params->anyError, 1);
        return 1;
    }

    std::vector<RLERun> runs;
    rle_compress_buffer(buffer, runs);
    buffer.clear();
    buffer.shrink_to_fit();

    // Store results
    (*params->perThreadRuns)[static_cast<size_t>(idx)] = std::move(runs);

    log_synchronized(params->logLock, "[Thread %d] Done: runs=%zu", idx,
        (*params->perThreadRuns)[static_cast<size_t>(idx)].size());

    return 0;
}

static bool get_file_size(const std::string& filename, uint64_t& sizeOut) {
    // Use std::ifstream to get size in a portable way for MinGW
    std::ifstream in(filename, std::ios::binary | std::ios::ate);
    if (!in) return false;
    std::streampos end = in.tellg();
    if (end < 0) return false;
    sizeOut = static_cast<uint64_t>(end);
    return true;
}

static void write_uint32_le(std::ofstream& out, uint32_t value) {
    char b[4];
    b[0] = static_cast<char>(value & 0xFF);
    b[1] = static_cast<char>((value >> 8) & 0xFF);
    b[2] = static_cast<char>((value >> 16) & 0xFF);
    b[3] = static_cast<char>((value >> 24) & 0xFF);
    out.write(b, 4);
}

int main(int argc, char* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "Usage: %s <input_file> <output_file> <num_threads>\n", argv[0]);
        return 1;
    }

    std::string inputFilename = argv[1];
    std::string outputFilename = argv[2];
    int numThreads = 0;
    try {
        numThreads = std::stoi(argv[3]);
    } catch (...) {
        std::fprintf(stderr, "Error: <num_threads> must be an integer.\n");
        return 1;
    }
    if (numThreads <= 0) {
        std::fprintf(stderr, "Error: <num_threads> must be > 0.\n");
        return 1;
    }

    uint64_t fileSize = 0;
    if (!get_file_size(inputFilename, fileSize)) {
        std::fprintf(stderr, "Error: Cannot open input file '%s'.\n", inputFilename.c_str());
        return 1;
    }

    if (fileSize == 0) {
        std::fprintf(stderr, "Info: Input file is empty. Producing empty output.\n");
        std::ofstream out(outputFilename, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::fprintf(stderr, "Error: Cannot open output file '%s' for writing.\n", outputFilename.c_str());
            return 1;
        }
        return 0;
    }

    if (static_cast<uint64_t>(numThreads) > fileSize) {
        numThreads = static_cast<int>(fileSize);
        if (numThreads <= 0) numThreads = 1;
    }

    CRITICAL_SECTION logLock;
    InitializeCriticalSection(&logLock);

    auto timeStart = std::chrono::high_resolution_clock::now();

    // Compute chunk boundaries
    uint64_t baseChunk = fileSize / static_cast<uint64_t>(numThreads);
    uint64_t remainder = fileSize % static_cast<uint64_t>(numThreads);

    std::vector<std::vector<RLERun>> perThreadRuns(static_cast<size_t>(numThreads));
    std::vector<ThreadParams*> params(static_cast<size_t>(numThreads), nullptr);
    std::vector<HANDLE> handles(static_cast<size_t>(numThreads), nullptr);
    LONG anyError = 0;

    uint64_t offset = 0;
    for (int i = 0; i < numThreads; ++i) {
        uint64_t len = baseChunk + (i < static_cast<int>(remainder) ? 1ull : 0ull);
        ThreadParams* p = new ThreadParams{
            i,
            inputFilename,
            offset,
            len,
            &perThreadRuns,
            &logLock,
            &anyError
        };
        params[static_cast<size_t>(i)] = p;
        HANDLE hThread = CreateThread(
            nullptr,
            0,
            WorkerThreadProc,
            p,
            0,
            nullptr
        );
        if (hThread == nullptr) {
            log_synchronized(&logLock, "[Main] ERROR: Failed to create thread %d.", i);
            InterlockedExchange(&anyError, 1);
            break;
        }
        handles[static_cast<size_t>(i)] = hThread;
        offset += len;
    }

    // Wait for threads
    for (HANDLE h : handles) {
        if (h) {
            WaitForSingleObject(h, INFINITE);
            CloseHandle(h);
        }
    }

    for (ThreadParams* p : params) {
        delete p;
    }

    if (anyError) {
        DeleteCriticalSection(&logLock);
        std::fprintf(stderr, "Aborting due to errors.\n");
        return 1;
    }

    // Merge per-thread runs with boundary correction
    std::vector<RLERun> merged;
    merged.reserve(1024);
    bool hasPrev = false;
    RLERun prev{ 0, 0 };
    for (int i = 0; i < numThreads; ++i) {
        const auto& runs = perThreadRuns[static_cast<size_t>(i)];
        for (const auto& r : runs) {
            if (!hasPrev) {
                prev = r;
                hasPrev = true;
            } else {
                if (prev.value == r.value && prev.count < 0xFFFFFFFFu) {
                    uint64_t sum = static_cast<uint64_t>(prev.count) + static_cast<uint64_t>(r.count);
                    prev.count = static_cast<uint32_t>(std::min<uint64_t>(sum, 0xFFFFFFFFull));
                } else {
                    merged.push_back(prev);
                    prev = r;
                }
            }
        }
    }
    if (hasPrev) {
        merged.push_back(prev);
    }

    // Write output file in simple RLE format: [1 byte value][4 byte little-endian count]
    std::ofstream out(outputFilename, std::ios::binary | std::ios::trunc);
    if (!out) {
        DeleteCriticalSection(&logLock);
        std::fprintf(stderr, "Error: Cannot open output file '%s' for writing.\n", outputFilename.c_str());
        return 1;
    }
    uint64_t outputSizeBytes = 0;
    for (const auto& r : merged) {
        char v = static_cast<char>(r.value);
        out.write(&v, 1);
        write_uint32_le(out, r.count);
        outputSizeBytes += 5ull;
    }
    out.close();

    auto timeEnd = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> elapsed = timeEnd - timeStart;

    double ratio = (fileSize == 0) ? 0.0 : static_cast<double>(outputSizeBytes) / static_cast<double>(fileSize);

    log_synchronized(&logLock, "[Main] Completed. Input: %llu bytes, Output: %llu bytes, Ratio: %.3f, Time: %.3f s",
        static_cast<unsigned long long>(fileSize), static_cast<unsigned long long>(outputSizeBytes), ratio, elapsed.count());

    DeleteCriticalSection(&logLock);
    return 0;
}


