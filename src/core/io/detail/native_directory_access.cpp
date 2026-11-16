#include "core/io/detail/native_directory_access.h"

#include "core/hash/sha256.h"
#include "core/io/detail/atomic_file_writer.h"
#include "core/io/file_query_contract.h"
#include "core/io/file_save_contract.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#define ARP_IO_DARWIN 1
#include <cerrno>
#include <fcntl.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#endif

namespace arp::core::io::detail {
namespace {

FileReadResult readFailure(FileIoStatus status, const char* diagnostic)
{
    FileReadResult result;
    result.status = status;
    result.backendKind = FileBackendKind::NativeDirectoryFileBackend;
    result.diagnosticId = diagnostic;
    return result;
}

#if defined(_WIN32)

struct NativeError {
    FileIoStatus status = FileIoStatus::Success;
    const char* diagnostic = nullptr;
};

NativeError error(DWORD code, const char* diagnostic)
{
    const auto status = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND
        ? FileIoStatus::MissingFile
        : code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION
            || code == ERROR_CANT_ACCESS_FILE
        ? FileIoStatus::PermissionDenied
        : code == ERROR_INSUFFICIENT_BUFFER || code == ERROR_MORE_DATA
        ? FileIoStatus::BudgetExceeded
        : code == ERROR_NOT_SUPPORTED || code == ERROR_INVALID_FUNCTION
        ? FileIoStatus::Unsupported
        : FileIoStatus::BackendUnavailable;
    return {status, diagnostic};
}

class NativeHandle final {
public:
    NativeHandle() = default;

    NativeHandle(HANDLE value, std::atomic_uint64_t& count) : value_(value), count_(&count)
    {
        if (valid())
            ++*count_;
    }

    NativeHandle(const NativeHandle&) = delete;
    NativeHandle& operator=(const NativeHandle&) = delete;

    NativeHandle(NativeHandle&& other) noexcept
        : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)),
          count_(std::exchange(other.count_, nullptr))
    {}

    NativeHandle& operator=(NativeHandle&& other) noexcept
    {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, INVALID_HANDLE_VALUE);
            count_ = std::exchange(other.count_, nullptr);
        }
        return *this;
    }

    ~NativeHandle() { reset(); }

    void reset() noexcept
    {
        if (valid() && CloseHandle(value_))
            --*count_;
        value_ = INVALID_HANDLE_VALUE;
        count_ = nullptr;
    }

    bool valid() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }

    HANDLE get() const noexcept { return value_; }

private:
    HANDLE value_ = INVALID_HANDLE_VALUE;
    std::atomic_uint64_t* count_ = nullptr;
};

core::pmr::Vector<wchar_t> wide(std::string_view text)
{
    core::pmr::Vector<wchar_t> result{&core::defaultCpuMemoryResource()};
    if (text.empty() || text.size() > INT_MAX)
        return result;
    const auto count = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!count)
        return result;
    result.resize(static_cast<std::size_t>(count) + 1);
    if (MultiByteToWideChar(CP_UTF8,
            MB_ERR_INVALID_CHARS,
            text.data(),
            static_cast<int>(text.size()),
            result.data(),
            count)
        != count)
        result.clear();
    return result;
}

NativeError narrow(
    const wchar_t* text, std::size_t count, core::pmr::String& result, std::size_t budget)
{
    if (!count || count > INT_MAX)
        return {FileIoStatus::InvalidRequest, "IO-LOCAL-NAME-ENCODING"};
    const auto bytes = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text, static_cast<int>(count), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return {FileIoStatus::InvalidRequest, "IO-LOCAL-NAME-ENCODING"};
    if (static_cast<std::size_t>(bytes) > budget)
        return {FileIoStatus::BudgetExceeded, "IO-LOCAL-NAME-BUDGET"};
    result.resize(static_cast<std::size_t>(bytes));
    const auto converted = WideCharToMultiByte(CP_UTF8,
                               WC_ERR_INVALID_CHARS,
                               text,
                               static_cast<int>(count),
                               result.data(),
                               bytes,
                               nullptr,
                               nullptr)
        == bytes;
    return converted ? NativeError{}
                     : NativeError{FileIoStatus::InvalidRequest, "IO-LOCAL-NAME-ENCODING"};
}

FileMetadata metadata(const BY_HANDLE_FILE_INFORMATION& info)
{
    FileMetadata value;
    value.kind = info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? FileEntryKind::Link
        : info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY            ? FileEntryKind::Directory
                                                                      : FileEntryKind::RegularFile;
    value.sizeBytes = value.kind == FileEntryKind::RegularFile
        ? (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow
        : 0;
    core::Sha256 hash;
    hash.update("ArpWindowsMetadataObservation/1");
    FileVersionEncoding::appendNumber(hash, info.dwVolumeSerialNumber);
    FileVersionEncoding::appendNumber(
        hash, (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
    FileVersionEncoding::appendNumber(hash, info.dwFileAttributes);
    FileVersionEncoding::appendNumber(hash, value.sizeBytes);
    FileVersionEncoding::appendNumber(hash,
        (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32)
            | info.ftLastWriteTime.dwLowDateTime);
    value.version = FileVersionEncoding::finish(hash, FileVersionKind::MetadataObservation);
    return value;
}

NativeError information(HANDLE handle, BY_HANDLE_FILE_INFORMATION& info)
{
    if (GetFileType(handle) != FILE_TYPE_DISK)
        return {FileIoStatus::Unsupported, "IO-LOCAL-NON-DISK-OBJECT"};
    if (!GetFileInformationByHandle(handle, &info))
        return error(GetLastError(), "IO-LOCAL-HANDLE-INFORMATION");
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        return {FileIoStatus::PermissionDenied, "IO-LOCAL-REPARSE-DENIED"};
    return {};
}

NativeError readAt(HANDLE file, std::uint64_t offset, std::uint8_t* output, std::size_t size)
{
    if (offset > static_cast<std::uint64_t>(INT64_MAX))
        return {FileIoStatus::InvalidRange, "IO-LOCAL-OFFSET"};
    LARGE_INTEGER position;
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN))
        return error(GetLastError(), "IO-LOCAL-SEEK");
    while (size) {
        const auto count = static_cast<DWORD>(std::min<std::size_t>(size, MAXDWORD));
        DWORD received = 0;
        if (!ReadFile(file, output, count, &received, nullptr))
            return error(GetLastError(), "IO-LOCAL-READ");
        if (!received)
            return {FileIoStatus::PartialReadDenied, "IO-LOCAL-TRUNCATED"};
        output += received;
        size -= received;
    }
    return {};
}

using NativeFile = HANDLE;
using NativeInformation = BY_HANDLE_FILE_INFORMATION;

bool directory(const NativeInformation& info)
{
    return info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
}

#elif defined(ARP_IO_DARWIN)

using NativeFile = int;
using NativeInformation = struct stat;

struct NativeError {
    FileIoStatus status = FileIoStatus::Success;
    const char* diagnostic = nullptr;
};

NativeError error(int code, const char* diagnostic)
{
    const auto status = code == ENOENT ? FileIoStatus::MissingFile
        : code == EACCES || code == EPERM || code == ELOOP || code == ENOTDIR
        ? FileIoStatus::PermissionDenied
        : code == ERANGE || code == ENOBUFS ? FileIoStatus::BudgetExceeded
        : code == ENOTSUP || code == ENOSYS ? FileIoStatus::Unsupported
                                            : FileIoStatus::BackendUnavailable;
    return {status, diagnostic};
}

class NativeHandle final {
public:
    NativeHandle() = default;

    NativeHandle(int value, std::atomic_uint64_t& count) : value_(value), count_(&count)
    {
        if (valid())
            ++*count_;
    }

    NativeHandle(const NativeHandle&) = delete;
    NativeHandle& operator=(const NativeHandle&) = delete;

    NativeHandle(NativeHandle&& other) noexcept
        : value_(std::exchange(other.value_, -1)), count_(std::exchange(other.count_, nullptr))
    {}

    NativeHandle& operator=(NativeHandle&& other) noexcept
    {
        if (this != &other) {
            reset();
            value_ = std::exchange(other.value_, -1);
            count_ = std::exchange(other.count_, nullptr);
        }
        return *this;
    }

    ~NativeHandle() { reset(); }

    void reset() noexcept
    {
        if (valid()) {
            ::close(value_);
            --*count_;
        }
        value_ = -1;
        count_ = nullptr;
    }

    bool valid() const noexcept { return value_ >= 0; }

    int get() const noexcept { return value_; }

private:
    int value_ = -1;
    std::atomic_uint64_t* count_ = nullptr;
};

bool directory(const NativeInformation& info)
{
    return S_ISDIR(info.st_mode);
}

FileMetadata metadata(const NativeInformation& info)
{
    FileMetadata value;
    value.kind = S_ISLNK(info.st_mode) ? FileEntryKind::Link
        : directory(info)              ? FileEntryKind::Directory
                                       : FileEntryKind::RegularFile;
    value.sizeBytes = S_ISREG(info.st_mode) ? static_cast<std::uint64_t>(info.st_size) : 0;
    core::Sha256 hash;
    hash.update("ArpDarwinMetadataObservation/1");
    FileVersionEncoding::appendNumber(hash, info.st_dev);
    FileVersionEncoding::appendNumber(hash, info.st_ino);
    FileVersionEncoding::appendNumber(hash, info.st_mode);
    FileVersionEncoding::appendNumber(hash, value.sizeBytes);
    FileVersionEncoding::appendNumber(hash, info.st_mtimespec.tv_sec);
    FileVersionEncoding::appendNumber(hash, info.st_mtimespec.tv_nsec);
    FileVersionEncoding::appendNumber(hash, info.st_ctimespec.tv_sec);
    FileVersionEncoding::appendNumber(hash, info.st_ctimespec.tv_nsec);
    value.version = FileVersionEncoding::finish(hash, FileVersionKind::MetadataObservation);
    return value;
}

NativeError information(int file, NativeInformation& info)
{
    if (::fstat(file, &info) < 0)
        return error(errno, "IO-LOCAL-HANDLE-INFORMATION");
    if (S_ISLNK(info.st_mode))
        return {FileIoStatus::PermissionDenied, "IO-LOCAL-REPARSE-DENIED"};
    if (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode))
        return {FileIoStatus::Unsupported, "IO-LOCAL-NON-DISK-OBJECT"};
    if (info.st_size < 0)
        return {FileIoStatus::InvalidRange, "IO-LOCAL-FILE-SIZE"};
    return {};
}

NativeError readAt(int file, std::uint64_t offset, std::uint8_t* output, std::size_t size)
{
    if (offset > static_cast<std::uint64_t>(INT64_MAX)
        || size > static_cast<std::uint64_t>(INT64_MAX) - offset)
        return {FileIoStatus::InvalidRange, "IO-LOCAL-OFFSET"};
    while (size) {
        const auto received = ::pread(
            file, output, std::min<std::size_t>(size, SSIZE_MAX), static_cast<off_t>(offset));
        if (received < 0 && errno == EINTR)
            continue;
        if (received < 0)
            return error(errno, "IO-LOCAL-READ");
        if (!received)
            return {FileIoStatus::PartialReadDenied, "IO-LOCAL-TRUNCATED"};
        output += received;
        size -= received;
        offset += received;
    }
    return {};
}
#endif

#if defined(_WIN32) || defined(ARP_IO_DARWIN)

// The range, when present, is extracted from the very stream being hashed.
NativeError scan(NativeFile file,
    std::uint64_t size,
    std::uint64_t maxBytes,
    std::size_t chunkBytes,
    const runtime::CancellationToken& cancel,
    FileVersionToken& version,
    std::uint64_t rangeOffset = 0,
    core::pmr::Vector<std::uint8_t>* output = nullptr)
{
    if (size > maxBytes)
        return {FileIoStatus::BudgetExceeded, "IO-LOCAL-VERSION-BUDGET"};
    core::pmr::Vector<std::uint8_t> chunk{&core::defaultCpuMemoryResource()};
    chunk.resize(static_cast<std::size_t>(std::min<std::uint64_t>(size, chunkBytes)));
    core::Sha256 hash;
    for (std::uint64_t offset = 0; offset < size;) {
        if (cancel.cancelled())
            return {FileIoStatus::Cancelled, "IO-LOCAL-CANCELLED"};
        const auto count =
            static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), size - offset));
        const auto read = readAt(file, offset, chunk.data(), count);
        if (read.diagnostic)
            return read;
        hash.update({reinterpret_cast<const char*>(chunk.data()), count});
        if (output && !output->empty()) {
            const auto begin = std::max(offset, rangeOffset);
            const auto end = std::min(offset + count, rangeOffset + output->size());
            if (begin < end)
                std::memcpy(output->data() + (begin - rangeOffset),
                    chunk.data() + (begin - offset),
                    static_cast<std::size_t>(end - begin));
        }
        offset += count;
    }
    version = FileVersionEncoding::finish(hash, FileVersionKind::ContentSha256);
    return {};
}

#endif

} // namespace

struct NativeDirectoryAccess::Impl {
    explicit Impl(const NativeDirectoryFileBackendDesc& config)
        : desc(config), scope(FileQueryContract::acquireBackendScope())
    {
#if defined(_WIN32)
        const auto module = GetModuleHandleW(L"ntdll.dll");
        if (module) {
            open = reinterpret_cast<decltype(open)>(GetProcAddress(module, "NtCreateFile"));
            setInformation = reinterpret_cast<decltype(setInformation)>(
                GetProcAddress(module, "NtSetInformationFile"));
            dosError = reinterpret_cast<decltype(dosError)>(
                GetProcAddress(module, "RtlNtStatusToDosError"));
        }
#endif
    }

    const NativeDirectoryFileBackendDesc& desc;
    std::uint64_t scope;
    std::atomic_uint64_t objects{0};
#if defined(_WIN32)
    decltype(&NtCreateFile) open = nullptr;
    decltype(&NtSetInformationFile) setInformation = nullptr;
    ULONG(WINAPI* dosError)(NTSTATUS) = nullptr;
    NativeHandle root;
    bool initialized = false;
    NativeError rootError;

    NativeError ensureRoot()
    {
        if (initialized)
            return rootError;
        const auto name = wide(desc.rootPath);
        if (name.empty()) {
            rootError = {FileIoStatus::InvalidRequest, "IO-LOCAL-ROOT-ENCODING"};
        } else {
            root = NativeHandle(CreateFileW(name.data(),
                                    FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                    nullptr),
                objects);
            if (!root.valid()) {
                rootError = error(GetLastError(), "IO-LOCAL-ROOT-OPEN");
            } else {
                BY_HANDLE_FILE_INFORMATION info{};
                rootError = information(root.get(), info);
                if (!rootError.diagnostic && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    rootError = {FileIoStatus::InvalidRequest, "IO-LOCAL-ROOT-NOT-DIRECTORY"};
            }
        }
        initialized = true;
        return rootError;
    }

    NativeHandle child(HANDLE parent,
        std::string_view segment,
        bool directory,
        NativeError& failure,
        bool createTemporary = false)
    {
        auto name = wide(segment);
        if (name.empty() || (name.size() - 1) * sizeof(wchar_t) > USHRT_MAX) {
            failure = {FileIoStatus::InvalidRequest, "IO-LOCAL-SEGMENT-ENCODING"};
            return {};
        }
        UNICODE_STRING unicode{};
        unicode.Buffer = name.data();
        unicode.Length = static_cast<USHORT>((name.size() - 1) * sizeof(wchar_t));
        unicode.MaximumLength = unicode.Length;
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = sizeof(attributes);
        attributes.RootDirectory = parent;
        attributes.ObjectName = &unicode;
        IO_STATUS_BLOCK result{};
        HANDLE opened = nullptr;
        const auto status = open(&opened,
            (createTemporary ? FILE_WRITE_DATA | DELETE : FILE_READ_DATA) | FILE_READ_ATTRIBUTES
                | SYNCHRONIZE,
            &attributes,
            &result,
            nullptr,
            FILE_ATTRIBUTE_NORMAL,
            createTemporary ? 0
                : directory ? FILE_SHARE_READ | FILE_SHARE_WRITE
                            : FILE_SHARE_READ,
            createTemporary ? FILE_CREATE : FILE_OPEN,
            FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT
                | (directory ? FILE_DIRECTORY_FILE : 0),
            nullptr,
            0);
        if (status < 0) {
            failure = error(dosError(status), "IO-LOCAL-RELATIVE-OPEN");
            return {};
        }
        NativeHandle handle(opened, objects);
        BY_HANDLE_FILE_INFORMATION info{};
        failure = information(handle.get(), info);
        if (failure.diagnostic) {
            if (createTemporary) {
                FILE_DISPOSITION_INFO disposition{TRUE};
                if (!SetFileInformationByHandle(
                        handle.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
                    failure = {FileIoStatus::BackendUnavailable, "IO-SAVE-TEMP-CLEANUP-FAILED"};
            }
            return {};
        }
        return handle;
    }

    NativeHandle resolve(std::string_view path, bool directory, NativeError& failure)
    {
        failure = ensureRoot();
        if (failure.diagnostic)
            return {};
        NativeHandle current;
        auto parent = root.get();
        if (path.empty()) {
            HANDLE duplicate = nullptr;
            // There is exactly one IO worker. Enumeration always restarts and
            // finishes before the next operation, so a duplicated root file
            // object's shared directory cursor cannot overlap another scan.
            if (!DuplicateHandle(GetCurrentProcess(),
                    parent,
                    GetCurrentProcess(),
                    &duplicate,
                    0,
                    FALSE,
                    DUPLICATE_SAME_ACCESS)) {
                failure = error(GetLastError(), "IO-LOCAL-ROOT-DUPLICATE");
                return {};
            }
            return NativeHandle(duplicate, objects);
        }
        std::size_t begin = 0;
        for (;;) {
            const auto separator = path.find('/', begin);
            const bool last = separator == std::string_view::npos;
            const auto segment = path.substr(begin, last ? path.size() - begin : separator - begin);
            auto next = child(parent, segment, !last || directory, failure);
            if (failure.diagnostic)
                return {};
            current = std::move(next);
            parent = current.get();
            if (last)
                return current;
            begin = separator + 1;
        }
    }
#elif defined(ARP_IO_DARWIN)
    NativeHandle root;
    bool initialized = false;
    NativeError rootError;

    NativeError ensureRoot()
    {
        if (initialized)
            return rootError;
        // Resolve the configured absolute root one segment at a time too:
        // no intermediate host-path symlink can silently redirect the mount.
        root = NativeHandle(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC), objects);
        if (!root.valid())
            rootError = error(errno, "IO-LOCAL-ROOT-OPEN");
        std::string_view path(desc.rootPath);
        std::size_t begin = 1;
        while (!rootError.diagnostic && begin < path.size()) {
            const auto end = path.find('/', begin);
            const auto segment =
                path.substr(begin, end == path.npos ? path.size() - begin : end - begin);
            if (!segment.empty()) {
                if (segment == "." || segment == "..") {
                    rootError = {FileIoStatus::InvalidRequest, "IO-LOCAL-ROOT-SEGMENT"};
                    break;
                }
                auto next = child(root.get(), segment, true, rootError);
                if (!rootError.diagnostic)
                    root = std::move(next);
            }
            if (end == path.npos)
                break;
            begin = end + 1;
        }
        initialized = true;
        return rootError;
    }

    NativeHandle child(int parent,
        std::string_view segment,
        bool isDirectory,
        NativeError& failure,
        bool createTemporary = false)
    {
        core::pmr::String name(segment, &core::defaultCpuMemoryResource());
        const auto flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK
            | (createTemporary ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY)
            | (isDirectory ? O_DIRECTORY : 0);
        NativeHandle opened(::openat(parent, name.c_str(), flags, S_IRUSR | S_IWUSR), objects);
        if (!opened.valid()) {
            failure = error(errno, "IO-LOCAL-RELATIVE-OPEN");
            return {};
        }
        NativeInformation info{};
        failure = information(opened.get(), info);
        if (failure.diagnostic)
            return {};
        return opened;
    }

    NativeHandle resolve(std::string_view path, bool isDirectory, NativeError& failure)
    {
        failure = ensureRoot();
        if (failure.diagnostic)
            return {};
        if (path.empty()) {
            // Independent directory cursor for every bounded enumeration.
            return child(root.get(), ".", true, failure);
        }
        NativeHandle current;
        int parent = root.get();
        std::size_t begin = 0;
        for (;;) {
            const auto end = path.find('/', begin);
            const bool last = end == path.npos;
            auto next = child(parent,
                path.substr(begin, last ? path.size() - begin : end - begin),
                !last || isDirectory,
                failure);
            if (failure.diagnostic)
                return {};
            current = std::move(next);
            parent = current.get();
            if (last)
                return current;
            begin = end + 1;
        }
    }
#endif
};

NativeDirectoryAccess::NativeDirectoryAccess(const NativeDirectoryFileBackendDesc& desc)
    : impl_(core::makeUnique<Impl>(desc))
{}

NativeDirectoryAccess::~NativeDirectoryAccess() = default;

bool NativeDirectoryAccess::supported() const noexcept
{
#if defined(_WIN32)
    return impl_->open && impl_->dosError && impl_->scope;
#elif defined(ARP_IO_DARWIN)
    return impl_->scope != 0;
#else
    return false;
#endif
}

void NativeDirectoryAccess::shutdown() noexcept
{
#if defined(_WIN32) || defined(ARP_IO_DARWIN)
    impl_->root.reset();
#endif
}

std::uint64_t NativeDirectoryAccess::openObjectCount() const noexcept
{
    return impl_->objects.load();
}

bool NativeDirectoryAccess::saveSupported() const noexcept
{
#if defined(_WIN32)
    return supported() && impl_->setInformation;
#elif defined(ARP_IO_DARWIN)
    return supported();
#else
    return false;
#endif
}

std::uint64_t NativeDirectoryAccess::saveScratchBytes() const noexcept
{
#if defined(_WIN32)
    const auto path = impl_->desc.maxPathBytes;
    constexpr auto fixed = offsetof(FILE_RENAME_INFORMATION, FileName) + sizeof(std::max_align_t)
        - 1 + sizeof(AtomicFileWriter::Suffix) * sizeof(wchar_t) + core::Sha256::digestByteCount;
    // UTF-16 leaf plus aligned rename storage; traversal is earlier and the
    // temporary basename has its own compile-time bound. Include scan storage.
    if (path > (UINT64_MAX - fixed) / (2 * sizeof(wchar_t)) - 1)
        return UINT64_MAX;
    const auto paths = (path + 1) * 2 * sizeof(wchar_t) + fixed;
    if (impl_->desc.ioChunkBytes > UINT64_MAX - paths)
        return UINT64_MAX;
    return paths + impl_->desc.ioChunkBytes;
#elif defined(ARP_IO_DARWIN)
    const auto path = impl_->desc.maxPathBytes;
    constexpr auto fixed = sizeof(AtomicFileWriter::Suffix) + core::Sha256::digestByteCount;
    if (path > (UINT64_MAX - fixed) / 2 - 1)
        return UINT64_MAX;
    const auto paths = (path + 1) * 2 + fixed;
    if (impl_->desc.ioChunkBytes > UINT64_MAX - paths)
        return UINT64_MAX;
    return paths + impl_->desc.ioChunkBytes;
#else
    return UINT64_MAX;
#endif
}

FileSaveResult NativeDirectoryAccess::save(const FileSaveRequest& request)
{
    FileSaveResult result;
    result.backendKind = FileBackendKind::NativeDirectoryFileBackend;
#if defined(_WIN32)
    const auto fail = [&](FileIoStatus status, const char* diagnostic) {
        result.fail(status, diagnostic);
        return result;
    };
    if (!impl_->desc.allowObservedBaselineReplace || !saveSupported())
        return fail(FileIoStatus::Unsupported, "IO-SAVE-READ-ONLY");
    if (request.cancellation.cancelled())
        return fail(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    const std::string_view path(request.path.data(), request.path.size());
    const auto separator = path.rfind('/');
    const auto parentPath =
        separator == std::string_view::npos ? std::string_view{} : path.substr(0, separator);
    const auto leaf = separator == std::string_view::npos ? path : path.substr(separator + 1);
    NativeError failure;
    auto parent = impl_->resolve(parentPath, true, failure);
    if (failure.diagnostic)
        return fail(failure.status, failure.diagnostic);
    auto previous = impl_->child(parent.get(), leaf, false, failure);
    if (failure.diagnostic && failure.status != FileIoStatus::MissingFile)
        return fail(failure.status, failure.diagnostic);
    if (request.precondition == FileSavePrecondition::MustBeMissing) {
        if (previous.valid())
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-PRECONDITION-EXISTS");
    } else {
        if (!previous.valid())
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-PRECONDITION-MISSING");
        BY_HANDLE_FILE_INFORMATION info{};
        failure = information(previous.get(), info);
        if (failure.diagnostic)
            return fail(failure.status, failure.diagnostic);
        if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            return fail(FileIoStatus::InvalidRequest, "IO-SAVE-DESTINATION-DIRECTORY");
        FileVersionToken baseline;
        failure = scan(previous.get(),
            metadata(info).sizeBytes,
            request.maxBaselineBytes,
            impl_->desc.ioChunkBytes,
            request.cancellation,
            baseline);
        if (failure.diagnostic)
            return fail(failure.status, failure.diagnostic);
        if (baseline != request.expectedVersion)
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-CONTENT-VERSION-MISMATCH");
    }

    // Complete all allocating preparation before creating any temporary file.
    const auto version = FileSaveContract::contentVersion(request);
    const auto leafName = wide(leaf);
    if (leafName.empty())
        return fail(FileIoStatus::InvalidRequest, "IO-SAVE-LEAF-ENCODING");
    const auto leafBytes = (leafName.size() - 1) * sizeof(wchar_t);
    // NT requires the full structure even when a one-character leaf ends
    // before its trailing alignment padding.
    const auto renameBytes = std::max<std::size_t>(
        sizeof(FILE_RENAME_INFORMATION), offsetof(FILE_RENAME_INFORMATION, FileName) + leafBytes);
    if (renameBytes > MAXDWORD)
        return fail(FileIoStatus::BudgetExceeded, "IO-SAVE-RENAME-BUDGET");
    core::pmr::Vector<std::max_align_t> renameStorage{&core::defaultCpuMemoryResource()};
    renameStorage.resize((renameBytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
    auto* rename = reinterpret_cast<FILE_RENAME_INFORMATION*>(renameStorage.data());
    rename->ReplaceIfExists = request.precondition == FileSavePrecondition::ContentSha256;
    rename->RootDirectory = parent.get();
    rename->FileNameLength = static_cast<DWORD>(leafBytes);
    std::memcpy(rename->FileName, leafName.data(), leafBytes);
    AtomicFileWriter::Suffix suffix;
    if (!AtomicFileWriter::temporarySuffix(suffix))
        return fail(FileIoStatus::BackendUnavailable, "IO-SAVE-TEMP-ID-EXHAUSTED");
    if (request.cancellation.cancelled())
        return fail(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    auto temporary = impl_->child(parent.get(), suffix, false, failure, true);
    if (failure.diagnostic)
        return fail(failure.status, failure.diagnostic);
    const auto discard = [&](FileIoStatus status, const char* diagnostic) {
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(
                temporary.get(), FileDispositionInfo, &disposition, sizeof(disposition)))
            return fail(FileIoStatus::BackendUnavailable, "IO-SAVE-TEMP-CLEANUP-FAILED");
        return fail(status, diagnostic);
    };
    const auto written = AtomicFileWriter::writeAndFlush(temporary.get(),
        {reinterpret_cast<const char*>(request.bytes.data()), request.bytes.size()},
        request.cancellation);
    if (written != AtomicFileWriter::WriteResult::Flushed)
        return discard(written == AtomicFileWriter::WriteResult::Cancelled
                ? FileIoStatus::Cancelled
                : FileIoStatus::BackendUnavailable,
            "IO-SAVE-TEMP-WRITE");
    previous.reset();
    if (request.cancellation.cancelled())
        return discard(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    IO_STATUS_BLOCK renameStatus{};
    const auto renamed = impl_->setInformation(temporary.get(),
        &renameStatus,
        rename,
        static_cast<ULONG>(renameBytes),
        FileRenameInformation);
    if (renamed < 0) {
        const auto code = impl_->dosError(renamed);
        const auto status = code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS
            ? FileIoStatus::VersionMismatch
            : error(code, "IO-SAVE-RENAME").status;
        return discard(status, "IO-SAVE-RENAME");
    }
    // No allocating work or cancellation overwrite after the commit point.
    result.status = FileIoStatus::Success;
    result.commitState = FileCommitState::Committed;
    result.committedVersion = version;

#elif defined(ARP_IO_DARWIN)
    const auto fail = [&](FileIoStatus status, const char* diagnostic) {
        result.fail(status, diagnostic);
        return result;
    };
    if (!impl_->desc.allowObservedBaselineReplace || !saveSupported())
        return fail(FileIoStatus::Unsupported, "IO-SAVE-READ-ONLY");
    if (request.cancellation.cancelled())
        return fail(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    const std::string_view path(request.path);
    const auto separator = path.rfind('/');
    const auto parentPath = separator == path.npos ? std::string_view{} : path.substr(0, separator);
    const auto leaf = separator == path.npos ? path : path.substr(separator + 1);
    NativeError failure;
    auto parent = impl_->resolve(parentPath, true, failure);
    if (failure.diagnostic)
        return fail(failure.status, failure.diagnostic);
    auto previous = impl_->child(parent.get(), leaf, false, failure);
    if (failure.diagnostic && failure.status != FileIoStatus::MissingFile)
        return fail(failure.status, failure.diagnostic);
    if (request.precondition == FileSavePrecondition::MustBeMissing) {
        if (previous.valid())
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-PRECONDITION-EXISTS");
    } else {
        if (!previous.valid())
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-PRECONDITION-MISSING");
        NativeInformation info{};
        failure = information(previous.get(), info);
        if (failure.diagnostic)
            return fail(failure.status, failure.diagnostic);
        if (directory(info))
            return fail(FileIoStatus::InvalidRequest, "IO-SAVE-DESTINATION-DIRECTORY");
        FileVersionToken baseline;
        failure = scan(previous.get(),
            metadata(info).sizeBytes,
            request.maxBaselineBytes,
            impl_->desc.ioChunkBytes,
            request.cancellation,
            baseline);
        if (failure.diagnostic)
            return fail(failure.status, failure.diagnostic);
        if (baseline != request.expectedVersion)
            return fail(FileIoStatus::VersionMismatch, "IO-SAVE-CONTENT-VERSION-MISMATCH");
    }
    // No owned allocations after temporary creation or the rename commit point.
    const auto version = FileSaveContract::contentVersion(request);
    const core::pmr::String leafName(leaf, &core::defaultCpuMemoryResource());
    AtomicFileWriter::Suffix suffix;
    if (!AtomicFileWriter::temporarySuffix(suffix))
        return fail(FileIoStatus::BackendUnavailable, "IO-SAVE-TEMP-ID-EXHAUSTED");
    if (request.cancellation.cancelled())
        return fail(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    NativeHandle temporary(::openat(parent.get(),
                               suffix,
                               O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                               S_IRUSR | S_IWUSR),
        impl_->objects);
    if (!temporary.valid())
        return fail(error(errno, "IO-SAVE-TEMP-CREATE").status, "IO-SAVE-TEMP-CREATE");
    const auto discard = [&](FileIoStatus status, const char* diagnostic) {
        if (::unlinkat(parent.get(), suffix, 0) < 0)
            return fail(FileIoStatus::BackendUnavailable, "IO-SAVE-TEMP-CLEANUP-FAILED");
        return fail(status, diagnostic);
    };
    const auto written = AtomicFileWriter::writeAndFlush(temporary.get(),
        {reinterpret_cast<const char*>(request.bytes.data()), request.bytes.size()},
        request.cancellation);
    if (written != AtomicFileWriter::WriteResult::Flushed)
        return discard(written == AtomicFileWriter::WriteResult::Cancelled
                ? FileIoStatus::Cancelled
                : FileIoStatus::BackendUnavailable,
            "IO-SAVE-TEMP-WRITE");
    if (request.cancellation.cancelled())
        return discard(FileIoStatus::Cancelled, "IO-SAVE-CANCELLED-BEFORE-COMMIT");
    const auto flags =
        request.precondition == FileSavePrecondition::MustBeMissing ? RENAME_EXCL : 0;
    if (::renameatx_np(parent.get(), suffix, parent.get(), leafName.c_str(), flags) < 0) {
        const auto code = errno;
        return discard(
            code == EEXIST ? FileIoStatus::VersionMismatch : error(code, "IO-SAVE-RENAME").status,
            "IO-SAVE-RENAME");
    }
    result.status = FileIoStatus::Success;
    result.commitState = FileCommitState::Committed;
    result.committedVersion = version;
#else
    (void)request;
    result.fail(FileIoStatus::Unsupported, "IO-SAVE-NATIVE-HOST-UNSUPPORTED");
#endif
    return result;
}

FileReadResult NativeDirectoryAccess::read(const FileReadRequest& request)
{
#if defined(_WIN32) || defined(ARP_IO_DARWIN)
    NativeError failure;
    auto file = impl_->resolve(request.path, false, failure);
    if (failure.diagnostic)
        return readFailure(failure.status, failure.diagnostic);
    NativeInformation info{};
    failure = information(file.get(), info);
    if (failure.diagnostic)
        return readFailure(failure.status, failure.diagnostic);
    if (directory(info))
        return readFailure(FileIoStatus::InvalidRequest, "IO-LOCAL-READ-DIRECTORY");
    const auto size = metadata(info).sizeBytes;
    const auto range = FileReadContract::resolveRange(request, size);
    if (range.diagnostic)
        return readFailure(range.status, range.diagnostic);
    if (range.size > std::numeric_limits<std::size_t>::max())
        return readFailure(FileIoStatus::BudgetExceeded, "IO-LOCAL-ADDRESS-BUDGET");
    FileReadResult result;
    result.bytes.resize(static_cast<std::size_t>(range.size));
    if (request.expectedVersion.kind == FileVersionKind::ContentSha256) {
        failure = scan(file.get(),
            size,
            request.maxVersionBytes,
            impl_->desc.ioChunkBytes,
            request.cancellation,
            result.version,
            range.offset,
            &result.bytes);
        if (!failure.diagnostic && result.version != request.expectedVersion)
            failure = {FileIoStatus::VersionMismatch, "IO-LOCAL-CONTENT-VERSION-MISMATCH"};
    } else {
        failure = readAt(file.get(), range.offset, result.bytes.data(), result.bytes.size());
    }
    if (failure.diagnostic)
        return readFailure(failure.status, failure.diagnostic);
    result.backendKind = FileBackendKind::NativeDirectoryFileBackend;
    return result;
#else
    (void)request;
    return readFailure(FileIoStatus::Unsupported, "IO-LOCAL-HOST-UNSUPPORTED");
#endif
}

FileQueryResult NativeDirectoryAccess::query(const FileQueryRequest& request)
{
    FileQueryResult result;
    result.backendKind = FileBackendKind::NativeDirectoryFileBackend;
#if defined(_WIN32) || defined(ARP_IO_DARWIN)
    NativeError failure;
    auto file =
        impl_->resolve(request.path, request.operation == FileQueryOperation::Enumerate, failure);
    if (failure.diagnostic) {
        result.fail(failure.status, failure.diagnostic);
        return result;
    }
    NativeInformation info{};
    failure = information(file.get(), info);
    if (failure.diagnostic) {
        result.fail(failure.status, failure.diagnostic);
        return result;
    }
    result.metadata = metadata(info);
    if (request.operation == FileQueryOperation::Stat) {
        if (request.versionPolicy == FileVersionPolicy::ContentSha256) {
            if (result.metadata.kind != FileEntryKind::RegularFile) {
                result.fail(FileIoStatus::Unsupported, "IO-LOCAL-CONTENT-VERSION-REQUIRES-FILE");
                return result;
            }
            failure = scan(file.get(),
                result.metadata.sizeBytes,
                request.maxVersionBytes,
                impl_->desc.ioChunkBytes,
                request.cancellation,
                result.metadata.version);
            if (failure.diagnostic)
                result.fail(failure.status, failure.diagnostic);
        }
        if (result.status == FileIoStatus::Success
            && FileQueryContract::resultBytes(result) > request.maxResultBytes)
            result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-METADATA-BUDGET");
        return result;
    }
#if defined(_WIN32)
    if (impl_->desc.directoryBufferBytes > MAXDWORD
        || impl_->desc.directoryBufferBytes % alignof(FILE_ID_BOTH_DIR_INFO)
        || impl_->desc.directoryBufferBytes < sizeof(FILE_ID_BOTH_DIR_INFO)) {
        result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-DIRECTORY-BUFFER");
        return result;
    }
    static_assert(alignof(std::uint64_t) >= alignof(FILE_ID_BOTH_DIR_INFO));
    core::pmr::Vector<std::uint64_t> storage{&core::defaultCpuMemoryResource()};
    storage.resize(impl_->desc.directoryBufferBytes / sizeof(std::uint64_t));
    auto* buffer = reinterpret_cast<std::uint8_t*>(storage.data());
    const auto bufferBytes = storage.size() * sizeof(std::uint64_t);
    core::pmr::Vector<FileDirectoryEntry> entries{&core::defaultCpuMemoryResource()};
    entries.reserve(request.maxScanEntries);
    std::uint64_t nameBytes = 0;
    bool restart = true;
    for (;;) {
        if (request.cancellation.cancelled()) {
            result.fail(FileIoStatus::Cancelled, "IO-LOCAL-CANCELLED");
            return result;
        }
        if (!GetFileInformationByHandleEx(file.get(),
                restart ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                buffer,
                static_cast<DWORD>(bufferBytes))) {
            const auto code = GetLastError();
            if (code == ERROR_NO_MORE_FILES)
                break;
            failure = error(code, "IO-LOCAL-ENUMERATE");
            result.fail(failure.status, failure.diagnostic);
            return result;
        }
        restart = false;
        std::size_t offset = 0;
        for (;;) {
            if (offset > bufferBytes - offsetof(FILE_ID_BOTH_DIR_INFO, FileName)) {
                result.fail(FileIoStatus::BackendUnavailable, "IO-LOCAL-DIRECTORY-RECORD");
                return result;
            }
            const auto* entry = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer + offset);
            if (entry->FileNameLength % sizeof(wchar_t)
                || entry->FileNameLength
                    > bufferBytes - offset - offsetof(FILE_ID_BOTH_DIR_INFO, FileName)) {
                result.fail(FileIoStatus::BackendUnavailable, "IO-LOCAL-DIRECTORY-NAME");
                return result;
            }
            const std::wstring_view name(entry->FileName, entry->FileNameLength / sizeof(wchar_t));
            if (name != L"." && name != L"..") {
                if (entries.size() >= request.maxScanEntries) {
                    result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-SCAN-ENTRY-BUDGET");
                    return result;
                }
                FileDirectoryEntry value;
                const auto conversion =
                    narrow(name.data(), name.size(), value.name, impl_->desc.maxPathBytes);
                if (conversion.diagnostic) {
                    result.fail(conversion.status, conversion.diagnostic);
                    return result;
                }
                if (value.name.size() > request.maxScanNameBytes - nameBytes) {
                    result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-SCAN-NAME-BUDGET");
                    return result;
                }
                nameBytes += value.name.size();
                value.metadata.kind = entry->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT
                    ? FileEntryKind::Link
                    : entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY ? FileEntryKind::Directory
                                                                       : FileEntryKind::RegularFile;
                value.metadata.sizeBytes = value.metadata.kind == FileEntryKind::RegularFile
                    ? static_cast<std::uint64_t>(entry->EndOfFile.QuadPart)
                    : 0;
                core::Sha256 hash;
                hash.update("ArpWindowsDirectoryEntryObservation/1");
                FileVersionEncoding::appendNumber(
                    hash, static_cast<std::uint64_t>(entry->FileId.QuadPart));
                FileVersionEncoding::appendNumber(
                    hash, static_cast<std::uint64_t>(entry->LastWriteTime.QuadPart));
                FileVersionEncoding::appendNumber(
                    hash, static_cast<std::uint64_t>(entry->ChangeTime.QuadPart));
                FileVersionEncoding::appendNumber(hash, entry->FileAttributes);
                value.metadata.version =
                    FileVersionEncoding::finish(hash, FileVersionKind::MetadataObservation);
                entries.push_back(std::move(value));
            }
            if (!entry->NextEntryOffset)
                break;
            if (entry->NextEntryOffset > bufferBytes - offset
                || entry->NextEntryOffset < offsetof(FILE_ID_BOTH_DIR_INFO, FileName)
                || entry->NextEntryOffset % alignof(FILE_ID_BOTH_DIR_INFO)) {
                result.fail(FileIoStatus::BackendUnavailable, "IO-LOCAL-DIRECTORY-OFFSET");
                return result;
            }
            offset += entry->NextEntryOffset;
        }
    }
    BY_HANDLE_FILE_INFORMATION after{};
    failure = information(file.get(), after);
    if (failure.diagnostic
        || after.ftLastWriteTime.dwHighDateTime != info.ftLastWriteTime.dwHighDateTime
        || after.ftLastWriteTime.dwLowDateTime != info.ftLastWriteTime.dwLowDateTime) {
        result.fail(failure.diagnostic ? failure.status : FileIoStatus::VersionMismatch,
            "IO-LOCAL-DIRECTORY-CHANGED-DURING-SCAN");
        return result;
    }

#elif defined(ARP_IO_DARWIN)
    // ATTR_BULK_REQUIRED defines the packed record order: length, returned
    // attribute_set_t, then ATTR_CMN_NAME's relative reference. memcpy avoids
    // assumptions about native record alignment.
    constexpr std::size_t prefix = sizeof(std::uint32_t) + sizeof(attribute_set_t);
    constexpr std::size_t minimum = prefix + sizeof(attrreference_t);
    const auto budget = impl_->desc.directoryBufferBytes;
    if (budget < minimum || budget % sizeof(std::uint64_t)
        || budget > std::numeric_limits<std::size_t>::max() - sizeof(std::uint64_t)) {
        result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-DIRECTORY-BUFFER");
        return result;
    }
    core::pmr::Vector<std::uint64_t> storage{&core::defaultCpuMemoryResource()};
    storage.resize((budget + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t));
    auto* buffer = reinterpret_cast<std::uint8_t*>(storage.data());
    core::pmr::Vector<FileDirectoryEntry> entries{&core::defaultCpuMemoryResource()};
    entries.reserve(request.maxScanEntries);
    std::uint64_t nameBytes = 0;
    struct attrlist attributes{};
    attributes.bitmapcount = ATTR_BIT_MAP_COUNT;
    attributes.commonattr = ATTR_BULK_REQUIRED;
    for (;;) {
        if (request.cancellation.cancelled()) {
            result.fail(FileIoStatus::Cancelled, "IO-LOCAL-CANCELLED");
            return result;
        }
        const auto count =
            ::getattrlistbulk(file.get(), &attributes, buffer, budget, FSOPT_NOFOLLOW);
        if (count < 0) {
            failure = error(errno, "IO-LOCAL-ENUMERATE");
            result.fail(failure.status, failure.diagnostic);
            return result;
        }
        if (!count)
            break;
        std::size_t offset = 0;
        for (int i = 0; i < count; ++i) {
            std::uint32_t length = 0;
            if (budget - offset < minimum) {
                result.fail(FileIoStatus::BackendUnavailable, "IO-LOCAL-DIRECTORY-RECORD");
                return result;
            }
            std::memcpy(&length, buffer + offset, sizeof(length));
            attribute_set_t returned{};
            std::memcpy(&returned, buffer + offset + sizeof(length), sizeof(returned));
            attrreference_t reference{};
            std::memcpy(&reference, buffer + offset + prefix, sizeof(reference));
            if (length < minimum || length > budget - offset
                || (returned.commonattr & ATTR_BULK_REQUIRED) != ATTR_BULK_REQUIRED
                || reference.attr_dataoffset < static_cast<std::int32_t>(sizeof(reference))
                || static_cast<std::uint64_t>(reference.attr_dataoffset) > length - prefix
                || reference.attr_length < 2
                || reference.attr_length > length - prefix - reference.attr_dataoffset) {
                result.fail(FileIoStatus::BackendUnavailable, "IO-LOCAL-DIRECTORY-NAME");
                return result;
            }
            const auto* name =
                reinterpret_cast<const char*>(buffer + offset + prefix + reference.attr_dataoffset);
            const std::string_view text(name, reference.attr_length - 1);
            if (name[reference.attr_length - 1] != '\0' || text.find('\0') != text.npos
                || core::Utf8Decoder::validate(text)) {
                result.fail(FileIoStatus::InvalidRequest, "IO-LOCAL-NAME-ENCODING");
                return result;
            }
            if (text.size() > impl_->desc.maxPathBytes
                || text.size() > request.maxScanNameBytes - nameBytes
                || entries.size() >= request.maxScanEntries) {
                result.fail(FileIoStatus::BudgetExceeded, "IO-LOCAL-SCAN-ENTRY-OR-NAME-BUDGET");
                return result;
            }
            FileDirectoryEntry entry;
            entry.name = text;
            NativeInformation childInfo{};
            if (::fstatat(file.get(), entry.name.c_str(), &childInfo, AT_SYMLINK_NOFOLLOW) < 0) {
                result.fail(
                    FileIoStatus::VersionMismatch, "IO-LOCAL-DIRECTORY-CHANGED-DURING-SCAN");
                return result;
            }
            if (!S_ISREG(childInfo.st_mode) && !S_ISDIR(childInfo.st_mode)
                && !S_ISLNK(childInfo.st_mode)) {
                result.fail(FileIoStatus::Unsupported, "IO-LOCAL-NON-DISK-OBJECT");
                return result;
            }
            entry.metadata = metadata(childInfo);
            nameBytes += text.size();
            entries.push_back(std::move(entry));
            offset += length;
        }
    }
    NativeInformation after{};
    failure = information(file.get(), after);
    if (failure.diagnostic || metadata(after).version != metadata(info).version) {
        result.fail(failure.diagnostic ? failure.status : FileIoStatus::VersionMismatch,
            "IO-LOCAL-DIRECTORY-CHANGED-DURING-SCAN");
        return result;
    }
#endif
    result = FileQueryContract::page(request, std::move(entries), impl_->scope);
    result.backendKind = FileBackendKind::NativeDirectoryFileBackend;
#else
    (void)request;
    result.fail(FileIoStatus::Unsupported, "IO-LOCAL-HOST-UNSUPPORTED");
#endif
    return result;
}

} // namespace arp::core::io::detail
