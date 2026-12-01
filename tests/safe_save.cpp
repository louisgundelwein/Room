// Focused checks for room::safeSave, the one publication path of every libroom writer.
#include "database.h"
#include "serialization.h"
#include "room_file_io.h"

#include <capnp/message.h>
#include <capnp/serialize.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>
#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#endif
#ifdef __linux__
#include <sys/xattr.h>
#include <endian.h>
#endif

namespace fs = std::filesystem;

namespace {

void require(bool condition, const std::string &message)
{
    if (!condition) throw std::runtime_error(message);
}

room::Database database(const std::string &generator)
{
    room::Database db;
    db.setGenerator(generator);
    return db;
}

// A database as the plain Cap'n Proto bytes Database::saveToFile writes without compression.
kj::Array<capnp::word> plainBytes(const std::string &generator)
{
    capnp::MallocMessageBuilder message;
    room::writeDatabase(message.initRoot<room::schema::Database>(), database(generator), {});
    return capnp::messageToFlatArray(message);
}

// Name prefix of safeSave's temporaries for this target.
std::string temporaryPrefix(const fs::path &target) { return "." + target.filename().string() + ".room-safe-save-"; }

// Temporaries left next to the target, i.e. failed cleanup.
int temporaries(const fs::path &target)
{
    int count = 0;
    for (const auto &entry : fs::directory_iterator(target.parent_path()))
        if (entry.path().filename().string().rfind(temporaryPrefix(target), 0) == 0) ++count;
    return count;
}

bool refused(const std::function<void()> &save, const std::string &needle)
{
    try { save(); } catch (const std::exception &e) { return std::string(e.what()).find(needle) != std::string::npos; }
    return false;
}

void staleRevisionRefused(const std::string &target)
{
    const auto opened = database("a").saveToFile(target, room::ViewType::Layout);
    require(opened == room::fileRevision(target), "returned revision differs from file");
    const auto external = database("b").saveToFile(target, room::ViewType::Layout);
    require(refused([&] { database("c").saveToFile(target, room::ViewType::Layout, {}, opened); }, "Save conflict"),
            "stale revision was not refused");
    require(room::fileRevision(target) == external, "stale save changed the file");
    const auto current = database("d").saveToFile(target, room::ViewType::Layout, {}, external);
    require(current == room::fileRevision(target), "returned revision differs from file");
    std::cout << "PASS stale revision refused, current revision accepted\n";
}

// Every framing publishes what it says, and the returned revision is that of the file bytes.
void framingFollowsOptions(const std::string &target)
{
    for (const bool compress : {false, true}) {
        room::SaveOptions options;
        options.compressFile = compress;
        const auto revision = database("framed").saveToFile(target, room::ViewType::Layout, options);
        std::ifstream in(target, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), {});
        require(room::isRoomZPayload(bytes.data(), bytes.size()) == compress, "framing differs from options");
        require(revision == room::fileRevision(target), "returned revision differs from file");
        require(room::Database::loadFromFile(target).generator() == "framed", "saved database does not load");
    }
    capnp::MallocMessageBuilder message;
    room::writeDatabase(message.initRoot<room::schema::Database>(), database("zstd"), {});
    const auto zstd = room::compressRoomMessageZstd(message);
    room::safeSave(target, kj::arrayPtr(zstd.data(), zstd.size()));
    require(room::Database::loadFromFile(target).generator() == "zstd", "zstd frame does not load");
    std::cout << "PASS plain, ROOMZ zlib and ROOMZ zstd saves publish their framing and file revision\n";
}

// The revision is SHA-256 of the file bytes (FIPS 180-2 test vectors, including a multi-block one).
void revisionIsSha256(const std::string &dir)
{
    const auto hex = [](const room::FileRevision &digest) {
        static const char *digits = "0123456789abcdef";
        std::string out;
        for (const unsigned char byte : digest) { out += digits[byte >> 4]; out += digits[byte & 15]; }
        return out;
    };
    const auto revisionOf = [&](const std::string &content) {
        const std::string file = dir + "/sha256.txt";
        std::ofstream(file, std::ios::binary) << content;
        return hex(room::fileRevision(file));
    };
    require(revisionOf("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of empty");
    require(revisionOf("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc");
    require(revisionOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            "SHA-256 of two blocks");
    require(revisionOf(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            "SHA-256 of a million bytes");
    std::cout << "PASS revision is SHA-256 of the file bytes\n";
}

#ifdef __linux__
// A named user ACL must survive replacement, including owner/group and the ACL mask.
void accessMetadataKept(const std::string &target)
{
    struct Entry { uint16_t tag, permissions; uint32_t id; };
    struct Acl { uint32_t version; Entry entries[5]; };
    const auto entry = [](uint16_t tag, uint16_t permissions, uint32_t id = UINT32_MAX) {
        return Entry{htole16(tag), htole16(permissions), htole32(id)};
    };
    const Acl acl{htole32(2), {entry(1, 6), entry(2, 4, getuid() + 1), entry(4, 0), entry(16, 4), entry(32, 0)}};
    const char *attribute = "system.posix_acl_access";
    require(setxattr(target.c_str(), attribute, &acl, sizeof(acl), 0) == 0, "set named access ACL");
    struct stat before, after;
    require(stat(target.c_str(), &before) == 0, "stat original metadata");
    database("ACL preserved").saveToFile(target, room::ViewType::Layout);
    require(stat(target.c_str(), &after) == 0 && before.st_uid == after.st_uid && before.st_gid == after.st_gid &&
            before.st_mode == after.st_mode, "owner/group/mode changed");
    Acl saved{};
    require(getxattr(target.c_str(), attribute, &saved, sizeof(saved)) == sizeof(saved) &&
            std::memcmp(&acl, &saved, sizeof(acl)) == 0, "named access ACL changed");
    require(removexattr(target.c_str(), attribute) == 0, "remove test ACL");
    std::cout << "PASS owner/group/mode and named access ACL preserved\n";
}
#endif

void failedValidationKeepsOriginal(const std::string &target)
{
#ifndef _WIN32
    chmod(target.c_str(), 0640);
#endif
    const auto before = room::fileRevision(target);
    const auto rejected = plainBytes("rejected");
    require(refused([&] { room::safeSave(target, rejected.asBytes(), {}, [](const std::string &) { throw std::runtime_error("injected"); }); },
                    "injected"),
            "validation failure did not propagate");
    require(room::fileRevision(target) == before, "failed validation changed the file");
    require(temporaries(target) == 0, "failed save left a temporary");
#ifdef _WIN32
    // Windows process ids are multiples of four, so this writer cannot be running.
    std::ofstream(fs::path(target).parent_path() / (temporaryPrefix(target) + "4000001-0")) << "crashed writer";
    require(temporaries(target) == 1, "crashed writer's temporary not created");
    database("after crash").saveToFile(target, room::ViewType::Layout);
    require(temporaries(target) == 0, "next save did not remove the crashed writer's temporary");
    std::cout << "PASS failed validation keeps original; next save removes a gone writer's temporary\n";
#else
    pid_t child = fork();
    require(child >= 0, "fork");
    if (!child) {
        room::safeSave(target, rejected.asBytes(), {}, [](const std::string &) { kill(getpid(), SIGKILL); });
        _exit(1);
    }
    int status;
    require(waitpid(child, &status, 0) == child && WIFSIGNALED(status), "writer was not killed mid-save");
    require(room::fileRevision(target) == before, "killed writer changed the file");
    require(temporaries(target) == 1, "killed writer left no temporary");

    database("kept mode").saveToFile(target, room::ViewType::Layout);
    struct stat st;
    require(stat(target.c_str(), &st) == 0 && (st.st_mode & 0777) == 0640, "save did not keep permissions");
    require(temporaries(target) == 0, "next save did not remove the crashed writer's temporary");
    std::cout << "PASS failed validation and killed writer keep original; next save removes the stale temporary; mode kept\n";
#endif
}

// Files that only look like temporaries are never removed, and none of them blocks a save:
// other names, numbers too large for a pid, a live owner, a directory.
void lookalikesKept(const std::string &target)
{
    const fs::path dir = fs::path(target).parent_path();
    const std::string name = fs::path(target).filename().string(), ours = temporaryPrefix(target);
    const std::vector<fs::path> files{
        dir / (name + ".tmp-2024-11"), dir / (name + ".tmp-999999-0"), dir / (name + ".tmp-77777777777777777777-1"),
        dir / (ours + "77777777777777777777-1"), dir / (ours + "12-x"), dir / (ours + "-1-1"), dir / (ours + "+5-1"),
#ifdef _WIN32
        dir / (ours + std::to_string(getpid()) + "-999999")};
#else
        dir / (ours + std::to_string(getppid()) + "-0")};
#endif
    for (const auto &f : files) { std::ofstream out(f); out << "user data"; }
    const auto directory = dir / (ours + "999999-0");
    fs::create_directory(directory);
    database("lookalikes").saveToFile(target, room::ViewType::Layout);
    for (const auto &f : files) require(fs::exists(f), "save removed " + f.string());
    require(fs::is_directory(directory), "save removed a directory");
    for (const auto &f : files) fs::remove(f);
    fs::remove(directory);
    std::cout << "PASS files that only look like temporaries are kept and do not block saves\n";
}

#ifndef _WIN32
// Two editors opened the same revision. With the lock held elsewhere, both must wait;
// after release exactly one publishes and the other is refused, never overwriting it.
void concurrentWritersSerialized(const std::string &target)
{
    const auto opened = room::fileRevision(target);
    const int lock = open((target + ".lock").c_str(), O_RDWR);
    require(lock >= 0 && flock(lock, LOCK_EX) == 0, "hold writer lock");
    pid_t writers[2];
    for (int i = 0; i < 2; ++i) {
        writers[i] = fork();
        require(writers[i] >= 0, "fork");
        if (!writers[i]) {
            close(lock);
            try {
                database("writer " + std::to_string(i)).saveToFile(target, room::ViewType::Layout, {}, opened);
                _exit(0);
            } catch (const std::exception &e) {
                _exit(std::string(e.what()).find("Save conflict") != std::string::npos ? 2 : 3);
            }
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (pid_t writer : writers) require(waitpid(writer, nullptr, WNOHANG) == 0, "writer did not wait for the lock");
    require(room::fileRevision(target) == opened, "file changed while the lock was held");
    require(flock(lock, LOCK_UN) == 0, "release writer lock");
    close(lock);
    int published = 0, conflicts = 0;
    for (pid_t writer : writers) {
        int status;
        require(waitpid(writer, &status, 0) == writer && WIFEXITED(status), "writer crashed");
        published += WEXITSTATUS(status) == 0;
        conflicts += WEXITSTATUS(status) == 2;
    }
    require(published == 1 && conflicts == 1, "expected one publish and one conflict");
    const auto saved = room::Database::loadFromFile(target);
    require(saved.generator() == "writer 0" || saved.generator() == "writer 1", "published file is not a writer's");
    std::cout << "PASS concurrent writers waited for the lock; one published, one refused\n";
}
#endif

// A read-only target refuses like an ordinary write would, although rename ignores its mode.
void readOnlyRefused(const std::string &target)
{
    database("writable").saveToFile(target, room::ViewType::Layout);
    const auto before = room::fileRevision(target);
    fs::permissions(target, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
    const bool ok = refused([&] { database("over read-only").saveToFile(target, room::ViewType::Layout); }, "read-only");
    fs::permissions(target, fs::perms::owner_write, fs::perm_options::add);
    require(ok, "save over a read-only file was not refused");
    require(room::fileRevision(target) == before && temporaries(target) == 0, "refused save changed the file or left a temporary");
    std::cout << "PASS read-only target refused; file unchanged\n";
}

// A writer that holds the lock too long makes a waiting save fail loudly instead of hanging.
// The holder is a second save in this process, paused in its validation step.
void lockTimeout(const std::string &target)
{
    const auto holding = plainBytes("holder"), blocked = plainBytes("blocked");
    std::atomic<bool> locked{false}, release{false};
    std::thread holder([&] {
        room::safeSave(target, holding.asBytes(), {}, [&](const std::string &) {
            locked = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });
    });
    while (!locked) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto start = std::chrono::steady_clock::now();
    const bool ok = refused([&] { room::safeSave(target, blocked.asBytes(), {}, {}, std::chrono::milliseconds(200)); }, "held by another process");
    const auto waited = std::chrono::steady_clock::now() - start;
    release = true;
    holder.join();
    require(ok && waited < std::chrono::seconds(2), "lock wait did not time out loudly");
    require(room::Database::loadFromFile(target).generator() == "holder", "timed out save changed the file");
    std::cout << "PASS lock wait times out with an error; only the holder published\n";
}

// Replacing a file with other hard links would split them; refuse instead.
void hardLinkRefused(const std::string &target)
{
    const auto before = room::fileRevision(target);
    const auto link = target + ".link";
    fs::create_hard_link(target, link);
    const bool ok = refused([&] { database("linked").saveToFile(target, room::ViewType::Layout); }, "hard links");
    fs::remove(link);
    require(ok && room::fileRevision(target) == before, "save over a hard-linked file was not refused");
    std::cout << "PASS hard-linked target refused; file unchanged\n";
}

#ifndef _WIN32
// A colleague's save created the lock with their umask (0644): flock needs no write access, so
// a user who may write the target must still be able to save it.
void lockFileNotWritableByUs(const std::string &target)
{
    database("lock owner").saveToFile(target, room::ViewType::Layout);
    chmod((target + ".lock").c_str(), 0444);
    const bool ok = !refused([&] { database("other user").saveToFile(target, room::ViewType::Layout); }, "");
    chmod((target + ".lock").c_str(), 0644);
    require(ok, "save refused because the writer lock file is not writable by this user");
    std::cout << "PASS save works with a lock file this user cannot write\n";
}
#endif

} // namespace

int main(int argc, char **argv)
{
    try {
        require(argc == 2, "usage: safe_save_test <scratch directory>");
        const fs::path dir = argv[1];
        fs::remove_all(dir);
        fs::create_directories(dir);
        const std::string target = (dir / "target.layout.room").string();
        revisionIsSha256(dir.string());
        staleRevisionRefused(target);
        framingFollowsOptions(target);
#ifdef __linux__
        accessMetadataKept(target);
#endif
        lookalikesKept(target);
        failedValidationKeepsOriginal(target);
#ifndef _WIN32
        concurrentWritersSerialized(target);
#endif
        readOnlyRefused(target);
        lockTimeout(target);
        hardLinkRefused(target);
#ifndef _WIN32
        lockFileNotWritableByUs(target);
#endif
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
