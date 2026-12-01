#include "database.h"
#include "room_file_io.h"
#include "serialization.h"

#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/io.h>

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace room {

Database::Database() = default;

void Database::recomputeFileSummary(ViewType fileView)
{
    m_fileView = fileView;
    m_fileSummary = FileSummary::fromLib(m_lib, fileView);
}

void Database::setFileSummary(FileSummary summary)
{
    m_fileSummary = std::move(summary);
    m_fileView = m_fileSummary.view;
}

FileRevision Database::saveToFile(const std::string &path, ViewType fileView, SaveOptions options,
                                  const std::optional<FileRevision> &expected)
{
    m_lib.recomputeAllBBoxes();
    m_lib.refreshIndex(fileView);
    recomputeFileSummary(fileView);

    capnp::MallocMessageBuilder message;
    writeDatabase(message.initRoot<schema::Database>(), *this, options);

    std::vector<std::uint8_t> framed;
    kj::Array<capnp::word> flat;
    kj::ArrayPtr<const kj::byte> bytes;
    if (options.compressFile) {
        framed = compressRoomMessage(message, options.compressLevel);
        bytes = kj::arrayPtr(framed.data(), framed.size());
    } else {
        flat = capnp::messageToFlatArray(message);
        bytes = flat.asBytes();
    }
    // Publish only what reopens: a file this library cannot load must not replace a good one.
    return safeSave(path, bytes, expected, [](const std::string &temporary) { (void)loadFromFile(temporary); });
}

Database Database::loadFromFile(const std::string &path)
{
    const std::vector<std::uint8_t> buffer = readRoomFileBytes(path);
    if (buffer.size() < sizeof(capnp::word) || buffer.size() % sizeof(capnp::word) != 0) {
        throw std::runtime_error("ROOM file too small: " + path);
    }

    // Cap'n Proto default traversalLimitInWords is 8 Mi words (~64 MiB). Wafer-scale
    // .layout.room files need a limit proportional to the message size.
    capnp::ReaderOptions readerOptions;
    readerOptions.traversalLimitInWords =
        (buffer.size() / sizeof(capnp::word)) * 2 + (1024 * 1024);
    capnp::FlatArrayMessageReader reader(
        kj::arrayPtr(reinterpret_cast<const capnp::word *>(buffer.data()),
                     buffer.size() / sizeof(capnp::word)),
        readerOptions);
    return readDatabase(reader.getRoot<schema::Database>());
}

} // namespace room
