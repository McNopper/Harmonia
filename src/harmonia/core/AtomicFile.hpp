#ifndef HARMONIA_CORE_ATOMICFILE_HPP
#define HARMONIA_CORE_ATOMICFILE_HPP

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace harmonia::core {

#if defined(_WIN32)
namespace atomic_file_detail {

/// Renames @p from over @p to with POSIX semantics (`FileRenameInfoEx` with
/// `FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS`): a handle that
/// is open on @p to keeps reading the previous complete file, and a handle opened afterwards
/// reads the new one. The plain `MoveFileEx` behind `std::filesystem::rename` refuses the
/// replacement while any reader has @p to open, which is exactly the moment a second agent
/// reads an entry. False with @p error set when the OS or the file system refuses it.
[[nodiscard]] inline bool
renameReplacingOpenTarget(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error) {
    const HANDLE handle = CreateFileW(from.c_str(),
                                      DELETE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return false;
    }
    const std::wstring& target = to.native();
    const DWORD targetBytes = static_cast<DWORD>(target.size() * sizeof(wchar_t));
    // One zeroed WCHAR after the name: the kernel reads FileName as a terminated string as
    // well as through FileNameLength, and without it reads past the buffer (measured: a
    // renamed file with a garbage name, or error 206, depending on what followed it).
    std::vector<std::byte> buffer(offsetof(FILE_RENAME_INFO, FileName) + targetBytes + sizeof(wchar_t));
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->RootDirectory = nullptr;
    info->FileNameLength = targetBytes;
    std::memcpy(info->FileName, target.c_str(), targetBytes);
    const BOOL renamed = SetFileInformationByHandle(handle, FileRenameInfoEx, info, static_cast<DWORD>(buffer.size()));
    const DWORD failure = GetLastError();
    CloseHandle(handle);
    if (!renamed) {
        error = std::error_code(static_cast<int>(failure), std::system_category());
        return false;
    }
    return true;
}

/// The results that mean the OS or the file system has no POSIX rename.
[[nodiscard]] constexpr bool renameNotSupported(int value) noexcept {
    return value == ERROR_INVALID_FUNCTION || value == ERROR_NOT_SUPPORTED || value == ERROR_INVALID_PARAMETER ||
           value == ERROR_CALL_NOT_IMPLEMENTED;
}

} // namespace atomic_file_detail
#endif

/// An error of this module in a log line. On Windows the code alone: the system's message
/// is localized, and its conversion to a narrow string can throw on this very path. Elsewhere
/// the C locale's English text of errno.
[[nodiscard]] inline std::string describeError(const std::error_code& error) {
#if defined(_WIN32)
    return "Windows error " + std::to_string(static_cast<unsigned long>(error.value()));
#else
    return error.message();
#endif
}

/// The complete bytes of @p path. On Windows the file is opened with `FILE_SHARE_DELETE`,
/// so a concurrent `writeFileAtomically` can replace it while it is read: this reader keeps
/// the previous complete file and a reader that opens later gets the new one. A file that
/// cannot be opened is an error (a missing one among them).
[[nodiscard]] inline std::expected<std::vector<std::byte>, std::string> readFile(const std::filesystem::path& path) {
#if defined(_WIN32)
    const HANDLE handle = CreateFileW(path.c_str(),
                                      GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr,
                                      OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL,
                                      nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return std::unexpected(
            "cannot open '" + path.string() + "' for reading (" +
            describeError(std::error_code(static_cast<int>(GetLastError()), std::system_category())) + ")");
    }
    std::vector<std::byte> bytes;
    std::array<char, 65536> buffer{};
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            const std::string failure =
                describeError(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
            CloseHandle(handle);
            return std::unexpected("cannot read '" + path.string() + "' (" + failure + ")");
        }
        if (read == 0) {
            break;
        }
        const std::span<const std::byte> chunk = std::as_bytes(std::span<const char>{buffer.data(), read});
        bytes.insert(bytes.end(), chunk.begin(), chunk.end());
    }
    CloseHandle(handle);
    return bytes;
#else
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::unexpected("cannot open '" + path.string() + "' for reading");
    }
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const char>{text});
    return std::vector<std::byte>{bytes.begin(), bytes.end()};
#endif
}

/// The temporary file @p path is written through: `<path>.<pid>.<serial>.tmp`, unique for
/// every write of every process and thread.
[[nodiscard]] inline std::filesystem::path atomicTemporaryPath(const std::filesystem::path& path) {
#if defined(_WIN32)
    const unsigned long processId = GetCurrentProcessId();
#else
    const long processId = static_cast<long>(getpid());
#endif
    static std::atomic<std::uint64_t> serial{0};
    const std::string suffix = "." + std::to_string(processId) + "." + std::to_string(serial.fetch_add(1)) + ".tmp";
    std::filesystem::path temporary = path;
    temporary += suffix;
    return temporary;
}

/// One complete write of @p bytes to @p path, all or nothing (C13): the bytes go to a
/// temporary file in the same directory and that file is renamed over @p path, so a reader
/// of @p path sees either the previous complete file or the new one, never a partial write.
/// Two agents sharing one directory (two processes, or two threads of one process) never
/// share a temporary file (`atomicTemporaryPath`). The temporary file is removed when the
/// write or the rename fails. On Windows the rename has POSIX semantics and replaces a
/// target that a cooperative reader (`readFile`) holds open; a reader that denies deletion
/// (an editor, a virus scan) refuses it for a moment, so the rename is retried for a quarter
/// of a second and then reported. Where the OS or the file system has no POSIX rename, the
/// plain rename takes its place.
[[nodiscard]] inline std::expected<void, std::string> writeFileAtomically(const std::filesystem::path& path,
                                                                          std::span<const std::byte> bytes) {
    const std::filesystem::path temporary = atomicTemporaryPath(path);

    const auto removeTemporary = [&temporary] {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    };
    const auto failure = [&](std::string what) {
        removeTemporary();
        return std::unexpected(std::move(what));
    };

    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return failure("cannot open '" + temporary.string() + "' for writing");
        }
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            return failure("cannot write '" + temporary.string() + "'");
        }
    }
    std::error_code renameError;
    for (int attempt = 0;; ++attempt) {
        renameError.clear();
#if defined(_WIN32)
        if (!atomic_file_detail::renameReplacingOpenTarget(temporary, path, renameError) &&
            renameError.category() == std::system_category() &&
            atomic_file_detail::renameNotSupported(renameError.value())) {
            // No POSIX rename here: the plain one, which a reader can refuse for a moment.
            renameError.clear();
            std::filesystem::rename(temporary, path, renameError);
        }
#else
        std::filesystem::rename(temporary, path, renameError); // atomic on POSIX
#endif
        if (!renameError || attempt >= 50) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (renameError) {
        return failure("cannot rename '" + temporary.string() + "' over '" + path.string() +
                       "': " + renameError.message());
    }
    return std::expected<void, std::string>{};
}

} // namespace harmonia::core

#endif // HARMONIA_CORE_ATOMICFILE_HPP
