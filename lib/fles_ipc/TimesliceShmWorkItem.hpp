// Copyright 2020 Jan de Cuveland <cmail@cuveland.de>
/// \file
/// \brief Defines the fles::TimesliceShmWorkItem serializable struct.
#pragma once

#include "TimesliceComponentDescriptor.hpp"
#include "TimesliceDescriptor.hpp"
#include <boost/archive/archive_exception.hpp>
#include <boost/interprocess/managed_shared_memory.hpp>
#include <boost/serialization/access.hpp>
#include <boost/serialization/string.hpp>
#include <boost/serialization/vector.hpp>
#include <boost/serialization/version.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid_serialize.hpp>
#include <cstddef>
#include <string>
#include <vector>
#include <cstdint>
#include <stdexcept>

namespace fles {

#pragma pack(1)
/**
 * \brief Shared memory layout of a timeslice's descriptors.
 *
 * Written by the producer into the managed shared memory, next to the data
 * blocks, and read in place by the workers. The fixed header is immediately
 * followed by \c num_components TimesliceComponentDescriptor entries.
 *
 * Only fixed-width, trivially copyable members are allowed here: no pointers,
 * std::string or std::vector, as their contents are not valid in another
 * process. Change \c layout_version whenever this layout changes.
 */
struct TimesliceShmDescriptorBlock {
  static constexpr uint32_t magic_value = 0x44535446; // "FTSD"
  static constexpr uint16_t layout_version = 1;

  uint32_t magic;
  uint16_t version;
  uint16_t header_size;
  /// The timeslice descriptor
  TimesliceDescriptor ts_desc;
  /// Number of component descriptors following this header
  uint64_t num_components;
  // followed by: TimesliceComponentDescriptor tsc_desc[num_components];

  /// Total size in bytes of a block with \p n components.
  static constexpr std::size_t size_for(std::size_t n) {
    return sizeof(TimesliceShmDescriptorBlock) +
           n * sizeof(TimesliceComponentDescriptor);
  }

  /// Pointer to the first component descriptor.
  TimesliceComponentDescriptor* tsc_desc() {
    return reinterpret_cast<TimesliceComponentDescriptor*>(this + 1);
  }
  [[nodiscard]] const TimesliceComponentDescriptor* tsc_desc() const {
    return reinterpret_cast<const TimesliceComponentDescriptor*>(this + 1);
  }

  /**
   * \brief Allocate and fill a descriptor block in \p shm (producer side).
   * \return The handle to store in TimesliceShmWorkItem::desc_handle.
   *
   * The block must be freed with deallocate() together with the data blocks
   * once the work item is completed.
   */
  static std::ptrdiff_t
  create(boost::interprocess::managed_shared_memory& shm,
         const TimesliceDescriptor& ts_desc,
         const std::vector<TimesliceComponentDescriptor>& tsc_desc) {
    void* mem = shm.allocate(size_for(tsc_desc.size()));
    auto* block = static_cast<TimesliceShmDescriptorBlock*>(mem);
    block->magic = magic_value;
    block->version = layout_version;
    block->header_size = sizeof(TimesliceShmDescriptorBlock);
    block->ts_desc = ts_desc;
    block->num_components = tsc_desc.size();
    for (std::size_t i = 0; i < tsc_desc.size(); ++i) {
      block->tsc_desc()[i] = tsc_desc[i];
    }
    return shm.get_handle_from_address(mem);
  }

  /// Free a descriptor block created with create() (producer side).
  static void deallocate(boost::interprocess::managed_shared_memory& shm,
                         std::ptrdiff_t handle) {
    shm.deallocate(shm.get_address_from_handle(handle));
  }

  /**
   * \brief Locate and validate a descriptor block (worker side).
   * \param expected_components Number of data blocks in the work item.
   */
  static const TimesliceShmDescriptorBlock&
  from_handle(const boost::interprocess::managed_shared_memory& shm,
              std::ptrdiff_t handle, std::size_t expected_components) {
    const auto* block = static_cast<const TimesliceShmDescriptorBlock*>(
        shm.get_address_from_handle(handle));
    if (block->magic != magic_value) {
      throw std::runtime_error("shm descriptor block: bad magic");
    }
    if (block->version != layout_version ||
        block->header_size != sizeof(TimesliceShmDescriptorBlock)) {
      throw std::runtime_error("shm descriptor block: layout mismatch");
    }
    if (block->num_components != expected_components) {
      throw std::runtime_error(
          "shm descriptor block: component count does not match work item");
    }
    return *block;
  }
};

/**
 * \brief %Timeslice shared memory work item struct.
 *
 * This is the payload of the work items published to the item workers. It is
 * never stored, so only the current version is accepted.
 */
struct TimesliceShmWorkItem {
  /// The UUID of the containing managed shared memory
  boost::uuids::uuid shm_uuid;
  /// The identifier string of the containing managed shared memory
  std::string shm_identifier;
  /// The timeslice descriptor
  //TimesliceDescriptor ts_desc{};
  std::ptrdiff_t desc_handle{};
  /// A vector of handles to the data blocks
  std::vector<std::ptrdiff_t> data;

  /// A vector of timeslice component descriptors
  std::vector<TimesliceComponentDescriptor> tsc_desc;

  friend class boost::serialization::access;
  /// Provide boost serialization access.
  template <class Archive>
  void serialize(Archive& ar, const unsigned int version) {
    if (version != 2) {
      throw boost::archive::archive_exception(
          boost::archive::archive_exception::unsupported_class_version,
          "fles::TimesliceShmWorkItem");
    }
    ar & shm_uuid;
    ar & shm_identifier;
    ar & desc_handle;
    ar & data;
  }

  /// Dump contents (for debugging).
  friend std::ostream& operator<<(std::ostream& os,
                                  const TimesliceShmWorkItem& i) {
    return os << "TimesliceShmWorkItem(shm_uuid=" << i.shm_uuid
              << ", shm_identifier=" << i.shm_identifier
              << ", desc_handle=" << i.desc_handle
              << ", components=" << i.data.size() << ")";
  }
};

#pragma pack()

} // namespace fles

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
BOOST_CLASS_VERSION(fles::TimesliceShmWorkItem, 2)
#pragma GCC diagnostic pop
