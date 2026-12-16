/* Copyright (C) 2026 FIAS, Goethe-Universität Frankfurt am Main
   SPDX-License-Identifier: GPL-3.0-only
   Author: Jan de Cuveland */

#include "TimesliceShmSink.hpp"
#include "SubTimeslice.hpp"
#include "Timeslice.hpp"
#include "Utility.hpp"
#include "TimesliceComponentDescriptor.hpp"
#include "TimesliceDescriptor.hpp"
#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <format>
#include <stdexcept>
#include <thread>
#include <utility>

namespace fles {

TimesliceShmSink::TimesliceShmSink(zmq::context_t& context,
                                   std::string shm_identifier,
                                   std::size_t buffer_size)
    : m_buffer(context, std::move(shm_identifier), buffer_size) {}

void TimesliceShmSink::put(std::shared_ptr<const Timeslice> timeslice) {
  handle_completions();
      std::cout << "original raw start_time: "
            << timeslice->timeslice_descriptor_.start_time
            << ", start_time(): " << timeslice->start_time() << '\n';
  const uint64_t id = timeslice->index();
  const uint64_t num_components = timeslice->num_components();
  TimesliceDescriptor ts_desc = timeslice->timeslice_descriptor_;
  std::vector<TimesliceComponentDescriptor> tsc_desc;
  tsc_desc.reserve(num_components);
  uint64_t size = 0;
  for (uint64_t c = 0; c < num_components; ++c) {
    tsc_desc.push_back(*timeslice->desc_ptr_[c]);
    size += tsc_desc.back().size;
  }

  if (size > m_buffer.get_size()) {
    throw std::runtime_error(std::format(
        "timeslice {} of size {} does not fit into shared memory of size {}",
        id, human_readable_count(size, true),
        human_readable_count(m_buffer.get_size(), true)));
  }

  // Wait for timeslices to be released until the allocation succeeds
  std::byte* buffer = nullptr;
  while ((buffer = m_buffer.allocate(std::max<uint64_t>(size, 1))) == nullptr) {
    if (m_buffer.empty()) {
      throw std::runtime_error(std::format(
          "failed to allocate {} for timeslice {} in empty shared memory",
          human_readable_count(size, true), id));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    handle_completions();
  }
  std::vector<std::ptrdiff_t> offsets;
  offsets.reserve(num_components);
  uint64_t position = 0;
  for (uint64_t c = 0; c < num_components; ++c) {
    std::memcpy(buffer + position, timeslice->data_ptr_[c], tsc_desc[c].size);
    offsets.push_back(m_buffer.offset_of(buffer) +
                      static_cast<std::ptrdiff_t>(position));
    position += tsc_desc[c].size;
  }

  m_buffer.send_work_item(ts_desc, tsc_desc, offsets,
                          reinterpret_cast<std::uintptr_t>(buffer));
}

void TimesliceShmSink::handle_completions() {
  while (auto completion = m_buffer.try_receive_completion()) {
    m_buffer.deallocate(reinterpret_cast<std::byte*>(completion->user_data));
  }
}

} // namespace fles
