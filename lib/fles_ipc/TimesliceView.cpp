// Copyright 2013 Jan de Cuveland <cmail@cuveland.de>

#include "TimesliceView.hpp"

#include "ItemWorkerProtocol.hpp"
#include "TimesliceComponentDescriptor.hpp"
#include "TimesliceShmWorkItem.hpp"

#include <boost/interprocess/interprocess_fwd.hpp>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>
#include <stdexcept>
namespace fles {

TimesliceView::TimesliceView(
    std::shared_ptr<boost::interprocess::managed_shared_memory> managed_shm,
    std::shared_ptr<const Item> work_item,
    const TimesliceShmWorkItem& timeslice_item)
    : managed_shm_(std::move(managed_shm)), work_item_(std::move(work_item)),
      timeslice_item_(timeslice_item) {

  const auto& block = TimesliceShmDescriptorBlock::from_handle(
      *managed_shm_, timeslice_item_.desc_handle, timeslice_item_.data.size());
  timeslice_descriptor_ = block.ts_desc;
  if (timeslice_descriptor_.num_components != timeslice_item_.data.size()) {
    throw std::runtime_error("TimesliceView: invalid work item, component "
                             "count mismatch");
  }
  tsc_desc_.assign(block.tsc_desc(), block.tsc_desc() + block.num_components);

  // initialize access pointer vectors
  data_ptr_.resize(num_components());
  desc_ptr_.resize(num_components());

  for (size_t c = 0; c < num_components(); ++c) {
    desc_ptr_.at(c) = &tsc_desc_.at(c);
    data_ptr_.at(c) = static_cast<uint8_t*>(
        managed_shm_->get_address_from_handle(timeslice_item_.data.at(c)));
  }

  // consistency check
  for (size_t c = 1; c < num_components(); ++c) {
    if (timeslice_descriptor_.index != desc_ptr_.at(c)->ts_num) {
      std::cerr << "TimesliceView consistency check failed: index="
                << timeslice_descriptor_.index << ", ts_num[" << c
                << "]=" << desc_ptr_.at(c)->ts_num << std::endl;
    }
  }
}

} // namespace fles
