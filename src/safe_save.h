#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <string>

#include <kj/common.h>

namespace room {

/// SHA-256 of a file's bytes; editors keep it from open-for-edit as a conflict token.
using FileRevision = std::array<unsigned char, 32>;

/// Hash the bytes currently on disk. Throws if the file cannot be read.
FileRevision fileRevision(const std::string &path);

/// The revision of bytes already read, for callers that keep the bytes they opened.
FileRevision bytesRevision(kj::ArrayPtr<const kj::byte> bytes);

/*!
 * Replace `path` with `bytes` (a framed ROOM message: plain, ROOMZ zlib or ROOMZ zstd).
 *
 * Under the persistent sibling `<path>.lock` (exclusive flock, LockFileEx on Windows, held throughout):
 * refuse if `expected` is given and the file's revision differs, if the existing
 * target is not writable (as an ordinary write would) or has other hard links (which a
 * replace would split), remove temporaries of crashed writers (only regular files of this
 * user, on Windows of any user, named `.<name>.room-safe-save-<pid>-<n>` whose process is gone), write such a
 * hidden sibling temporary, fsync it, run `validate` on the temporary's path (Database::saveToFile
 * reopens it there), rename it over the target and fsync the directory (on Windows: MoveFileExW
 * with write-through).
 * Existing owner, group, mode and access ACL are preserved before publication; if that
 * cannot be done, refuse with the original unchanged. On Windows owner and ACL are not
 * carried over: the replacement gets the folder's inherited ACL.
 * Any failure throws and leaves the target untouched; nothing after the rename throws
 * (a failed directory flush is printed to stderr), so a caller that must update its own
 * state on success computes that state inside `validate`. Symlinks are resolved first,
 * so the link target is replaced. Waiting for the lock gives up with an error after
 * `lockTimeout`. Returns the revision of the published bytes.
 */
FileRevision safeSave(const std::string &path, kj::ArrayPtr<const kj::byte> bytes,
                      const std::optional<FileRevision> &expected = {},
                      const std::function<void(const std::string &temporary)> &validate = {},
                      std::chrono::milliseconds lockTimeout = std::chrono::seconds(10));

} // namespace room
