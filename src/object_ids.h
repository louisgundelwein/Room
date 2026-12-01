#pragma once

#include "block.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace room {

/*!****************************************************************************************
 * \brief Which list of a Block an object id points into.
 *****************************************************************************************/
enum class ObjectKind { Shape, Instance, Net };

/*!****************************************************************************************
 * \brief Position of one object: Block::shapes(), instances() or nets() at index.
 *****************************************************************************************/
struct ObjectRef {
    ObjectKind kind;
    std::size_t index;
};

/*!****************************************************************************************
 * \brief Throws std::runtime_error when two objects of the block share a non-zero id.
 *
 * Ids are unique per block across shapes, instances and nets. 0 means unassigned.
 *****************************************************************************************/
void validateObjectIds(const Block &block);

/*!****************************************************************************************
 * \brief Gives every object with id 0 the next id after the largest one ever given in the block.
 *
 * Validates first. Ids continue above Block::highestId() and every id present, so ids of
 * deleted objects are never given out again; highestId() is raised to the largest id.
 * Visits shapes, then instances, then nets, each in list order, so the same block always
 * gets the same ids.
 * \return Number of ids assigned.
 *****************************************************************************************/
std::size_t assignMissingObjectIds(Block &block);

/*!****************************************************************************************
 * \brief Finds the object with a non-zero id, or nothing.
 *****************************************************************************************/
std::optional<ObjectRef> findObjectById(const Block &block, std::uint64_t id);

} // namespace room
