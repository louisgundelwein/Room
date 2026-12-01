#include "safe_save.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/file.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif
#endif

namespace room {
namespace {

[[noreturn]] void fail(const std::string &what)
{
    throw std::system_error(errno, std::generic_category(), what);
}

struct Descriptor {
    int fd;
    Descriptor(int value, const std::string &what) : fd(value)
    {
        if (fd < 0) fail(what);
    }
    ~Descriptor() { close(fd); }
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
};

// Platform layer: everything below that differs between POSIX and Windows lives here.
#ifdef _WIN32
using Pid = DWORD;

[[noreturn]] void failWindows(const std::string &what)
{
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

HANDLE osHandle(int fd) { return reinterpret_cast<HANDLE>(_get_osfhandle(fd)); }

// Binary mode: text mode would turn every LF byte of a message into CRLF.
int openFile(const std::filesystem::path &path, int flags)
{
    return _wopen(path.c_str(), flags | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
}

// Exclusive LockFileEx lock; false while another handle holds it.
bool tryLock(int fd, const std::string &what)
{
    OVERLAPPED whole{};
    if (LockFileEx(osHandle(fd), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &whole))
        return true;
    if (GetLastError() != ERROR_LOCK_VIOLATION) failWindows(what);
    return false;
}

void unlock(int fd)
{
    OVERLAPPED whole{};
    UnlockFileEx(osHandle(fd), 0, MAXDWORD, MAXDWORD, &whole);
}

// A process whose id cannot be opened as invalid, or that has exited, is gone. Anything else
// (for example access denied) counts as running.
bool processGone(Pid pid)
{
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
    const bool exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
    CloseHandle(process);
    return exited;
}

// No uid to compare on Windows; only the writer's pid decides.
bool ownRegularFile(const std::filesystem::path &path)
{
    return std::filesystem::symlink_status(path).type() == std::filesystem::file_type::regular;
}

// _commit is FlushFileBuffers: data and file metadata reach the disk.
void flushFile(int fd, const std::string &path)
{
    if (_commit(fd)) fail("Flush " + path);
}

// Number of names of the file at `path`, or nothing if there is none. The CRT's stat always
// reports one link on Windows, so ask the file system.
std::optional<unsigned long> linkCount(const std::filesystem::path &path)
{
    const HANDLE file = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::nullopt;
        failWindows("Stat " + path.string());
    }
    BY_HANDLE_FILE_INFORMATION info;
    const bool ok = GetFileInformationByHandle(file, &info);
    const DWORD error = GetLastError();
    CloseHandle(file);
    if (!ok) {
        SetLastError(error);
        failWindows("Stat " + path.string());
    }
    return info.nNumberOfLinks;
}

// Owner/group ids, mode bits and POSIX ACLs have no Windows counterpart here: the temporary
// gets the folder's inherited ACL like any new file there. Read-only targets were already refused.
void restrictTemporary(int, const std::string &) {}
void preserveAccess(const std::string &, int) {}

// Atomic replace on the same volume. WRITE_THROUGH returns only once the rename is on disk,
// which is what the directory flush does on POSIX; Windows has no directory handle to flush.
void publish(const std::filesystem::path &temporary, const std::filesystem::path &target)
{
    if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        failWindows("Atomic replace " + target.string());
}
#else
using Pid = pid_t;

int openFile(const std::filesystem::path &path, int flags) { return open(path.c_str(), flags | O_CLOEXEC, 0666); }

// Exclusive flock; false while another descriptor holds it.
bool tryLock(int fd, const std::string &what)
{
    while (flock(fd, LOCK_EX | LOCK_NB)) {
        if (errno == EWOULDBLOCK) return false;
        if (errno != EINTR) fail(what);
    }
    return true;
}

void unlock(int fd) { flock(fd, LOCK_UN); }

bool processGone(Pid pid) { return kill(pid, 0) != 0 && errno == ESRCH; }

// Only this user's regular files; symlinks and other users' files are never touched.
bool ownRegularFile(const std::filesystem::path &path)
{
    struct stat st;
    return lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid();
}

void flushFile(int fd, const std::string &path)
{
    if (fsync(fd)) fail("Flush " + path);
}

// Number of names of the file at `path`, or nothing if there is none.
std::optional<unsigned long> linkCount(const std::filesystem::path &path)
{
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return static_cast<unsigned long>(st.st_nlink);
    if (errno != ENOENT) fail("Stat " + path.string());
    return std::nullopt;
}

// The replacement must not be readable by others before its final rights are applied.
void restrictTemporary(int temporary, const std::string &name)
{
    if (fchmod(temporary, 0600)) fail("Restrict temporary for " + name);
}

// Replacement must retain access rights, including named ACL entries. Apply after writing:
// writing or changing ownership can clear set-id bits. Refuse before publication on any error.
void preserveAccess(const std::string &name, int temporary)
{
    Descriptor original(open(name.c_str(), O_RDONLY | O_CLOEXEC), "Open metadata of " + name);
    struct stat st, fresh;
    if (fstat(original.fd, &st) || fstat(temporary, &fresh)) fail("Read ownership of " + name);
    if ((fresh.st_uid != st.st_uid || fresh.st_gid != st.st_gid) && fchown(temporary, st.st_uid, st.st_gid))
        fail("Preserve owner/group of " + name);
    if (fchmod(temporary, st.st_mode & 07777)) fail("Preserve permissions of " + name);
#ifdef __linux__
    constexpr const char *attribute = "system.posix_acl_access";
    const auto size = fgetxattr(original.fd, attribute, nullptr, 0);
    if (size < 0) {
        if (errno != ENODATA && errno != ENOTSUP) fail("Read access ACL of " + name);
        // The sibling may have inherited an ACL from the directory; absence also matters.
        if (fremovexattr(temporary, attribute) && errno != ENODATA && errno != ENOTSUP)
            fail("Remove inherited access ACL for " + name);
    } else {
        std::vector<char> acl(static_cast<size_t>(size));
        if (fgetxattr(original.fd, attribute, acl.data(), acl.size()) != size)
            fail("Read access ACL of " + name);
        if (fsetxattr(temporary, attribute, acl.data(), acl.size(), 0))
            fail("Preserve access ACL of " + name);
    }
#else
    throw std::runtime_error("Cannot preserve access ACL on this platform: " + name);
#endif
}

// Every check is done: after the rename the save has happened and must not be reported as
// failed. A failing directory flush only weakens durability across a power loss, so it is
// printed instead of thrown.
void publish(const std::filesystem::path &temporary, const std::filesystem::path &target)
{
    Descriptor dir(open(target.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC),
                   "Open directory of " + target.string());
    if (rename(temporary.c_str(), target.c_str())) fail("Atomic replace " + target.string());
    if (fsync(dir.fd))
        std::fprintf(stderr, "ROOM: saved %s, but flushing its directory failed: %s\n", target.c_str(), std::strerror(errno));
}
#endif

// Exclusive lock on the sibling `.lock` file. The file stays on disk: unlinking it
// would let a waiting writer and a new writer lock different inodes. Gives up loudly after
// `timeout`, so a hung writer cannot freeze its waiters.
struct WriterLock : Descriptor {
    WriterLock(const std::string &target, std::chrono::milliseconds timeout)
        : Descriptor(openFile(target + ".lock", O_CREAT | O_RDWR), "Open writer lock " + target + ".lock")
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!tryLock(fd, "Acquire writer lock " + target + ".lock")) {
            if (std::chrono::steady_clock::now() >= deadline)
                throw std::runtime_error("Writer lock " + target + ".lock is held by another process; gave up after " +
                                         std::to_string(timeout.count()) + " ms");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    ~WriterLock() { unlock(fd); }
};

// Temporaries are hidden and carry a marker no user picks: .<target name>.room-safe-save-<pid>-<n>.
std::string temporaryPrefix(const std::filesystem::path &target)
{
    return "." + target.filename().string() + ".room-safe-save-";
}

// Remove temporaries that crashed writers of this target left behind: regular files of this
// user (of any user on Windows) with exactly our name pattern whose writer process is gone. Anything else is left alone.
void removeStaleTemporaries(const std::filesystem::path &target)
{
    const auto prefix = temporaryPrefix(target);
    for (const auto &entry : std::filesystem::directory_iterator(target.parent_path())) {
        const auto name = entry.path().filename().string();
        if (name.rfind(prefix, 0) != 0) continue;
        const char *cursor = name.data() + prefix.size(), *end = name.data() + name.size();
        unsigned long long pid = 0, counter = 0;
        const auto [afterPid, pidError] = std::from_chars(cursor, end, pid);
        if (pidError != std::errc() || afterPid == cursor || afterPid == end || *afterPid != '-') continue;
        const auto [afterCounter, counterError] = std::from_chars(afterPid + 1, end, counter);
        if (counterError != std::errc() || afterCounter == afterPid + 1 || afterCounter != end) continue;
        if (pid == 0 || pid > static_cast<unsigned long long>(std::numeric_limits<Pid>::max())) continue;
        if (!ownRegularFile(entry.path()) || !processGone(static_cast<Pid>(pid))) continue;
        std::filesystem::remove(entry.path());
    }
}

// Sibling temporary, created with the umask applied like an ordinary new file.
// Removed unless published.
struct Temporary {
    std::filesystem::path path;
    int fd = -1;
    explicit Temporary(const std::filesystem::path &target)
    {
        static std::atomic<unsigned> counter{0};
        do {
            path = target.parent_path() / (temporaryPrefix(target) + std::to_string(getpid()) + "-" + std::to_string(counter++));
            fd = openFile(path, O_CREAT | O_EXCL | O_WRONLY);
        } while (fd < 0 && errno == EEXIST);
        if (fd < 0) fail("Create temporary " + path.string());
    }
    // Windows cannot rename a file that is still open, so close before publishing.
    void close()
    {
        if (fd >= 0 && ::close(fd)) fail("Close " + path.string());
        fd = -1;
    }
    ~Temporary()
    {
        if (fd >= 0) ::close(fd);
        std::error_code ignored;
        if (!path.empty()) std::filesystem::remove(path, ignored);
    }
    Temporary(const Temporary &) = delete;
    Temporary &operator=(const Temporary &) = delete;
};

void writeAll(int fd, const void *data, std::size_t size, const std::string &path)
{
    const auto *p = static_cast<const char *>(data);
    while (size) {
        const auto n = write(fd, p, static_cast<unsigned>(std::min<std::size_t>(size, 1u << 30)));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail("Write " + path);
        p += n; size -= static_cast<std::size_t>(n);
    }
}

// SHA-256 (FIPS 180-4). Used to detect changes, so a small local copy avoids a crypto dependency.
class Sha256 {
public:
    void update(const unsigned char *data, std::size_t size)
    {
        m_length += size;
        while (size) {
            const std::size_t n = std::min(size, m_block.size() - m_used);
            std::memcpy(m_block.data() + m_used, data, n);
            m_used += n; data += n; size -= n;
            if (m_used == m_block.size()) { compress(); m_used = 0; }
        }
    }
    FileRevision finish()
    {
        const std::uint64_t bits = m_length * 8;
        const unsigned char one = 0x80, zero = 0;
        update(&one, 1);
        while (m_used != 56) update(&zero, 1);
        for (int i = 7; i >= 0; --i) { const auto byte = static_cast<unsigned char>(bits >> (8 * i)); update(&byte, 1); }
        FileRevision digest;
        for (std::size_t i = 0; i < 32; ++i) digest[i] = static_cast<unsigned char>(m_state[i / 4] >> (24 - 8 * (i % 4)));
        return digest;
    }

private:
    static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void compress()
    {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = std::uint32_t(m_block[4 * i]) << 24 | std::uint32_t(m_block[4 * i + 1]) << 16 |
                   std::uint32_t(m_block[4 * i + 2]) << 8 | std::uint32_t(m_block[4 * i + 3]);
        for (int i = 16; i < 64; ++i)
            w[i] = w[i - 16] + (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
                   (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10));
        std::uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];
        std::uint32_t e = m_state[4], f = m_state[5], g = m_state[6], h = m_state[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        m_state[0] += a; m_state[1] += b; m_state[2] += c; m_state[3] += d;
        m_state[4] += e; m_state[5] += f; m_state[6] += g; m_state[7] += h;
    }

    std::uint32_t m_state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> m_block{};
    std::size_t m_used = 0;
    std::uint64_t m_length = 0;
};

} // namespace

FileRevision fileRevision(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read file: " + path);
    Sha256 hash;
    std::vector<char> chunk(1 << 20);
    while (in.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) || in.gcount() > 0)
        hash.update(reinterpret_cast<const unsigned char *>(chunk.data()), static_cast<std::size_t>(in.gcount()));
    if (in.bad()) throw std::runtime_error("Failed to read file: " + path);
    return hash.finish();
}

FileRevision bytesRevision(kj::ArrayPtr<const kj::byte> bytes)
{
    Sha256 hash;
    hash.update(bytes.begin(), bytes.size());
    return hash.finish();
}

FileRevision safeSave(const std::string &path, kj::ArrayPtr<const kj::byte> bytes,
                      const std::optional<FileRevision> &expected,
                      const std::function<void(const std::string &temporary)> &validate,
                      std::chrono::milliseconds lockTimeout)
{
    const auto target = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
    const std::string name = target.string();

    WriterLock lock(name, lockTimeout);
    removeStaleTemporaries(target);
    if (expected && fileRevision(name) != *expected)
        throw std::runtime_error("Save conflict: " + name + " changed since it was opened");
    // Refuse a read-only target like an ordinary write would; rename alone ignores its mode.
    if (access(name.c_str(), F_OK) == 0 && access(name.c_str(), W_OK) != 0) fail("Target is read-only: " + name);

    Temporary tmp(target);
    const auto links = linkCount(target);
    if (links && *links > 1)
        throw std::runtime_error(name + " has " + std::to_string(*links) +
                                 " hard links; replacing it would leave the other names with the old content");
    const bool replacing = links.has_value();
    if (replacing) restrictTemporary(tmp.fd, name);
    writeAll(tmp.fd, bytes.begin(), bytes.size(), tmp.path.string());
    if (replacing) preserveAccess(name, tmp.fd);
    flushFile(tmp.fd, tmp.path.string());
    tmp.close();

    const std::string temporary = tmp.path.string();
    if (validate) validate(temporary);
    const auto revision = fileRevision(temporary);

    publish(tmp.path, target);
    tmp.path.clear();
    return revision;
}

} // namespace room
