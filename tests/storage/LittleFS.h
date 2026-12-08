// Host filesystem adapter for tests of the production Inventory implementation.
#pragma once
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <limits>
#include <set>
#include <string>
#include <vector>

#define FILE_READ "r"
#define FILE_WRITE "w"

struct FsFaults {
    bool failNextWrite = false;
    bool failNextFlush = false;
    bool failNextRead = false;
    bool failNextRename = false;
    bool failNextDirectoryOpen = false;
    bool failNextDirectoryRead = false;
    std::set<std::string> failRemovePaths;
    size_t readCalls = 0;
    size_t reportedTotal = 10 * 1024 * 1024;
    size_t reportedUsed = std::numeric_limits<size_t>::max();
};

struct FileState {
    std::filesystem::path path;
    std::string name;
    std::fstream stream;
    std::vector<std::filesystem::path> entries;
    size_t position = 0;
    bool directory = false;
    bool open = false;
};

class File {
public:
    File() = default;
    File(const std::filesystem::path& path, const char* mode, FsFaults* faults)
        : state_(std::make_shared<FileState>()), faults_(faults) {
        state_->path = path;
        state_->name = path.filename().string();
        state_->directory = std::filesystem::is_directory(path);
        if (state_->directory) {
            for (const auto& entry : std::filesystem::directory_iterator(path))
                state_->entries.push_back(entry.path());
            state_->open = true;
        } else {
            const auto flags = std::strcmp(mode, FILE_WRITE) == 0
                                   ? std::ios::out | std::ios::binary | std::ios::trunc
                                   : std::ios::in | std::ios::binary;
            state_->stream.open(path, flags);
            state_->open = state_->stream.is_open();
        }
    }
    explicit operator bool() const { return state_ && state_->open; }
    bool isDirectory() const { return state_ && state_->directory; }
    const char* name() const { return state_ ? state_->name.c_str() : ""; }
    size_t size() const { return *this && !isDirectory() ? std::filesystem::file_size(state_->path) : 0; }
    size_t read(uint8_t* data, size_t size) {
        if (!*this) return 0;
        if (faults_) {
            ++faults_->readCalls;
            if (faults_->failNextRead) { faults_->failNextRead = false; return 0; }
        }
        state_->stream.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(size));
        return static_cast<size_t>(state_->stream.gcount());
    }
    size_t write(const uint8_t* data, size_t size) {
        if (!*this) return 0;
        if (faults_ && faults_->failNextWrite) {
            faults_->failNextWrite = false;
            const size_t partial = size / 2;
            state_->stream.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(partial));
            return partial;
        }
        state_->stream.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        return state_->stream ? size : 0;
    }
    void flush() {
        if (!state_ || !state_->stream.is_open()) return;
        state_->stream.flush();
        if (faults_ && faults_->failNextFlush) {
            faults_->failNextFlush = false;
            state_->stream.close();
            std::filesystem::resize_file(state_->path, std::filesystem::file_size(state_->path) / 2);
        }
    }
    void close() {
        if (!state_) return;
        if (state_->stream.is_open()) state_->stream.close();
        state_->open = false;
    }
    File openNextFile() {
        if (faults_ && faults_->failNextDirectoryRead) {
            faults_->failNextDirectoryRead = false;
            errno = EIO;
            return File();
        }
        if (!*this || !isDirectory() || state_->position >= state_->entries.size()) return File();
        return File(state_->entries[state_->position++], FILE_READ, faults_);
    }
private:
    std::shared_ptr<FileState> state_;
    FsFaults* faults_ = nullptr;
};

class LittleFSClass : public FsFaults {
public:
    bool formatted = false;
    bool mounted = false;
    std::filesystem::path root;

    bool begin(bool, const char*, unsigned, const char*) { mounted = formatted; return mounted; }
    void end() { mounted = false; }
    bool format() {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        formatted = true;
        return true;
    }
    std::filesystem::path resolve(const char* path) const {
        return root / std::filesystem::path(path).relative_path();
    }
    bool exists(const char* path) const { return mounted && std::filesystem::exists(resolve(path)); }
    bool mkdir(const char* path) { return mounted && std::filesystem::create_directory(resolve(path)); }
    File open(const char* path, const char* mode = FILE_READ) {
        if (std::strcmp(path, "/spools") == 0 && failNextDirectoryOpen) {
            failNextDirectoryOpen = false;
            errno = EIO;
            return File();
        }
        return mounted ? File(resolve(path), mode, this) : File();
    }
    bool remove(const char* path) {
        if (failRemovePaths.count(path)) return false;
        return mounted && std::filesystem::remove(resolve(path));
    }
    bool rename(const char* from, const char* to) {
        if (!mounted || failNextRename) { failNextRename = false; return false; }
        std::error_code error;
        std::filesystem::rename(resolve(from), resolve(to), error);
        return !error;
    }
    size_t totalBytes() const { return reportedTotal; }
    size_t usedBytes() const {
        if (reportedUsed != std::numeric_limits<size_t>::max()) return reportedUsed;
        size_t used = 0;
        if (std::filesystem::exists(root))
            for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
                if (entry.is_regular_file()) used += entry.file_size();
        return used;
    }
};

extern LittleFSClass LittleFS;
