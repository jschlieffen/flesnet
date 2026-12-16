//#include "memory_test.hpp"
#include "timeslice_sources.hpp"
#include "MergingSource.hpp"
#include "StorableMicroslice.hpp"
#include "StorableTimeslice.hpp"
//#include "OptionValues.hpp"
#include "Timeslice.hpp"
#include "TimesliceInputArchive.hpp"
#include "TimesliceSource.hpp"
#include "TimesliceAutoSource.hpp"
#include "CommonOptions.hpp"
#include "System.hpp"
#include "Utility.hpp"
#include "log.hpp"
#include "log_program_options.hpp"
#include "TimesliceShmWorkItem.hpp"
#include "TimesliceView.hpp"
#include <boost/program_options.hpp>
#include <boost/program_options/options_description.hpp>
#include <boost/program_options/variables_map.hpp>
#include <stdexcept>
#include <string>
#include <chrono>
#include <memory>
#include <ratio>
#include<thread>
#include <tuple>
#include<typeinfo>
#include <sys/resource.h>
#include <vector>
#include "sys/types.h"
#include "sys/sysinfo.h"
#include "stdlib.h"
#include "stdio.h"
#include "string.h"
#include <ratio>
#include "GitRevision.hpp"
#include <malloc.h>
#include <iostream>


void timeslice_sources_options::parse_options(int argc, char* argv[]){

  std::stringstream desc_sstr;
  desc_sstr << std::endl
    << "Usage:" << std::endl
    << "\t timeslice_sources -i input1.tsa [ input2.tsa ... ] " << std::endl << std::endl
    << "Only for test purposes"
    << std::endl << std::endl
    << "Command line options";
  boost::program_options::options_description desc(desc_sstr.str());
    logging::add_program_options(desc);
    desc.add_options()
          ("version,V", "print version string")
          ("help,h", "produce help message")
          ("input-archives,i", boost::program_options::value<std::vector<std::string>>(&inputs)
                                            ->multitoken()
                                            ->value_name("<space-separated-tsa-files>"),
                    "Paths to input timeslice archives (.tsa).")
          ("input-archives-files,I", boost::program_options::value<std::vector<std::string>>(&input_files)
                                            ->multitoken()
                                            ->value_name("<space-separated-tsa-files>"),
                    "Paths to input timeslice archives (.tsa) for the shm check.")
          ("check-sink,c",boost::program_options::value<bool>(&check_sink)
                                                ->implicit_value(check_sink),
            "checks for timeslice-descriptor in shm"
          )
      ("output-uri,o",
      boost::program_options::value<std::vector<std::string>>()->multitoken()->value_name(
          "scheme://host/path?param=value ..."),
      "specify an output. The URI scheme determines the type of output, "
      "which can be one of:\n"
      " 'file' \t(write to an output file archive),\n"
      " 'shm' \t(write to a flesnet shared memory segment managed by this "
      "process),\n"
      " 'tcp' \t(enable timeslice publisher on given address).\n"
      "Supported parameters for 'file':\n"
      " 'c' \t(compression 'none' (default) or 'zstd'),\n"
      " 'items' \t(limit number of timeslices per file to given number, "
      "create sequence of output archive files; use placeholder %n in "
      "filename),\n"
      " 'bytes' \t(limit number of bytes per file to given number, create "
      "sequence of output archive files; use placeholder "
      "%n in filename).\n"
      " Example: 'file:///tmp/output%n.tsa?items=100&c=zstd'.\n"
      "Supported parameters for 'shm':\n"
      " 'size' \t(size of the shared memory buffer, supports units like MiB "
      "or GB; default: 1GiB).\n"
      " Example: 'shm://127.0.0.1/tsclient_0?size=4GiB'.\n"
      "Supported parameters for 'tcp':\n"
      " 'hwm' \t(high-water mark for the publisher, in TS, TS drop happens "
      "if more buffered; default: 1).\n"
      " Example: 'tcp://*:5556?hwm=2'.");
  boost::program_options::variables_map vm;
  boost::program_options::store(boost::program_options::parse_command_line(argc, argv, desc), vm);
  boost::program_options::notify(vm);
  try {
    auto options = fles::log_options(vm);
    logging::setup(options);
  } catch (std::runtime_error const& e) {
    throw ParametersException(e.what());
  }
  if (vm.count("help") != 0u) {
    std::cout << "archive_validator, git revision " << g_GIT_REVISION << std::endl;
    std::cout << desc << std::endl;
    exit(EXIT_SUCCESS);
  }

  if (vm.count("version") != 0u) {
    std::cout << "archive_validator " << g_PROJECT_VERSION_GIT << ", git revision "
              << g_GIT_REVISION << std::endl;
    exit(EXIT_SUCCESS);
  }

};

static bool check_descriptor_in_shm(
    const boost::interprocess::managed_shared_memory& shm,
    const fles::Timeslice& ts, const fles::Timeslice& ref) {
  using Block = fles::TimesliceShmDescriptorBlock;

  const auto* view = dynamic_cast<const fles::TimesliceView*>(&ts);
  if (view == nullptr) {
    L_(error) << "ts " << ts.index() << ": does not come from shm";
    return false;
  }

  const std::ptrdiff_t handle = view->desc_handle();
  const std::size_t shm_size = shm.get_size();
  if (handle < 0 ||
      static_cast<std::size_t>(handle) + sizeof(Block) > shm_size) {
    L_(error) << "ts " << ts.index() << ": descriptor block at offset "
              << handle << " is outside of the shm segment (size "
              << shm_size << ")";
    return false;
  }
  const auto* block =
      static_cast<const Block*>(shm.get_address_from_handle(handle));

  bool ok = true;
  auto fail = [&](const std::string& what) {
    L_(error) << "ts " << ref.index() << ": shm descriptor: " << what;
    ok = false;
  };

  if (block->magic != Block::magic_value) {
    fail("bad magic");
    return false;
  }
  if (block->version != Block::layout_version) {
    fail("wrong layout version " + std::to_string(block->version));
  }
  if (block->header_size != sizeof(Block)) {
    fail("wrong header size " + std::to_string(block->header_size));
  }
  if (static_cast<std::size_t>(handle) +
          Block::size_for(block->num_components) > shm_size) {
    fail("component descriptors extend beyond the shm segment");
    return false;
  }

  if (block->ts_desc.index != ref.index()) {
    fail("index " + std::to_string(block->ts_desc.index) + " != " +
         std::to_string(ref.index()));
  }
  // if (block->ts_desc.start_time != ref.start_time()) {
  //   fail("start time " + std::to_string(block->ts_desc.start_time) + " != " +
  //        std::to_string(ref.start_time()));
  // }
  if (block->ts_desc.duration != ref.duration()) {
    fail("duration " + std::to_string(block->ts_desc.duration) + " != " +
         std::to_string(ref.duration()));
  }
  if (block->ts_desc.flags != ref.flags()) {
    fail("flags " + std::to_string(block->ts_desc.flags) + " != " +
         std::to_string(ref.flags()));
  }
  if (block->ts_desc.num_core_microslices != ref.num_core_microslices()) {
    fail("num core microslices " +
         std::to_string(block->ts_desc.num_core_microslices) + " != " +
         std::to_string(ref.num_core_microslices()));
  }
  if (block->ts_desc.num_components != ref.num_components() ||
      block->num_components != ref.num_components()) {
    fail("num components " + std::to_string(block->num_components) + " != " +
         std::to_string(ref.num_components()));
    return false;
  }

  // Component descriptors, as stored in shm
  for (uint64_t c = 0; c < block->num_components; ++c) {
    const auto& d = block->tsc_desc()[c];
    if (d.size != ref.size_component(c)) {
      fail("component " + std::to_string(c) + " size " +
           std::to_string(d.size) + " != " +
           std::to_string(ref.size_component(c)));
    }
    if (d.num_microslices != ref.num_microslices(c)) {
      fail("component " + std::to_string(c) + " num microslices " +
           std::to_string(d.num_microslices) + " != " +
           std::to_string(ref.num_microslices(c)));
    }
  }

  if (ok) {
    std::cout << "ts " << ref.index() << ": descriptor found in shm at offset "
              << handle << " (magic 0x" << std::hex << block->magic << std::dec
              << ", " << block->num_components << " components)\n";
  }
  return ok;
}

void timeslice_sources_class::Application(const std::vector<std::string>& inputs, const bool check_sink, 
                                          const std::vector<std::string>& input_files ,const std::vector<std::string>& output_uris){

    std::unique_ptr<fles::TimesliceSource> ts_source = std::make_unique<fles::TimesliceAutoSource> (inputs);
    if (!check_sink){
      while(std::shared_ptr<fles::Timeslice> timeslice =  ts_source->get()){
      std::shared_ptr<fles::Timeslice> timeslice_2 = ts_source->get();
      //std::shared_ptr<fles::Timeslice> timeslice_2 = timeslice;
      if (timeslice && timeslice_2) {
          std::cout<<"Both pointers are not null\n";
      }
      if (timeslice == timeslice_2) {
          std::cout << "Both shared_ptrs point to the same object\n";
      } else {
          std::cout << "Shared_ptrs point to different objects\n"<< timeslice << " "<<timeslice_2 <<std::endl;
          
      }
      std::cout<<"timeslice 1: "<<timeslice->index()<<std::endl;
      std::cout<<"timeslice 2: "<<timeslice_2->index()<<std::endl;
      // timeslice.reset();
      // timeslice.reset();
      sleep(10);
      }
    }else{
      // for (const auto& output_uri : output_uris) {
      //   zmq::context_t zmq_context_{1};
      //   std::vector<std::unique_ptr<fles::TimesliceSink>> sinks_;
      //   UriComponents uri{output_uri};
      //   std::size_t size = UINT64_C(1) << 30; // 1 GiB
      //   for (auto& [key, value] : uri.query_components) {
      //     if (key == "size") {
      //       size = fles::SizeValue::parse(value);
      //     } else if (key == "datasize" || key == "descsize" || key == "n") {
      //       throw std::runtime_error("query parameter no longer supported for "
      //                               "scheme shm: " +
      //                               key + " (use size instead, e.g. size=4GiB)");
      //     } else {
      //       throw std::runtime_error(
      //           "query parameter not implemented for scheme " + uri.scheme +
      //           ": " + key);
      //     }
      //   }
      //   const auto shm_identifier = split(uri.path, "/").at(0);
      //   sinks_.push_back(std::make_unique<fles::TimesliceShmSink>(
      //       zmq_context_, shm_identifier, size));
      // }
      std::unique_ptr<fles::TimesliceSource> ts_source_files = std::make_unique<fles::TimesliceAutoSource> (input_files);
      std::vector<std::string> output_uris_ = output_uris;
      while(std::shared_ptr<fles::Timeslice> timeslice = ts_source->get()){
        std::shared_ptr<fles::Timeslice> corr_ts = ts_source_files->get();
        if (!corr_ts) {
          L_(fatal) << "reference archive has fewer timeslices";
          break;
        }
      boost::interprocess::managed_shared_memory shm(
          boost::interprocess::open_read_only, "fles_in");
        //std::size_t errors = 0;
        if (!check_descriptor_in_shm(shm, *timeslice, *corr_ts)) {
          L_(fatal) << "descriptor check in shm failed";
        }
        if (timeslice->index() != corr_ts->index()) {
            L_(fatal) << "Timeslice index is false: ";
        }
        if (timeslice->start_time() != corr_ts->start_time()) {
            L_(fatal) << "Timeslice start time is false: ";
        }
        if (timeslice->duration() != corr_ts->duration()) {
            L_(fatal) << "Timeslice duration is false: ";
        }
        if (timeslice->flags() != corr_ts->flags()) {
            L_(fatal) << "Timeslice flags are false: ";
        }
        if (timeslice->num_core_microslices() != corr_ts->num_core_microslices()) {
            L_(fatal) << "Timeslice number of core microslices is false: " << timeslice->num_core_microslices() << "ref: "<<corr_ts->num_core_microslices();
        }
        if (timeslice->num_components() != corr_ts->num_components()) {
            L_(fatal) << "Timeslice number of components is false: ";
        }
        for (uint64_t c = 0; c < timeslice->num_components(); c++) {
          if (corr_ts->num_microslices(c) != timeslice->num_microslices(c)) {
            L_(error) << "Timeslice components " << c << " have different amount of microslices: " << "A TS" << timeslice->num_microslices(c) << "B TS: " << corr_ts->num_microslices(c);
          }
          uint64_t n = 0;
          for (n = 0; n < timeslice->num_microslices(c); n++) {
            auto b_ms = timeslice->get_microslice(c, n);
            auto b_desc = timeslice->descriptor(c, n);
            auto a_ms = corr_ts->get_microslice(c, n);

            uint64_t m = 0;
            for (m = 0; m < b_desc.size; m++) {
              if (b_ms.content()[m] != a_ms.content()[m]) {
                L_(error) << "Microslice content different (" << m << ")";
              }
            }

            if (m == 0) {
              L_(error) << "Did not check the microslices in component " << c;
            }
          }
          if (n == timeslice->num_core_microslices()) {
              L_(status) << "all microslices of component "<<c<<" are correct";
          }
          if (n == 0) {
            L_(error) << "Did not check component: " << c;
          }
        }

        L_(status) << "timeslice: " << timeslice->index() << "ok";

        // std::cout<<"index: "<<timeslice->index()<<std::endl;
        // std::cout<<"start time: "<<timeslice->start_time()<<std::endl;
        // std::cout<<"start time ref: "<<corr_ts->start_time()<<std::endl;
        // std::cout<<"duration: "<<timeslice->duration()<<std::endl;
        // std::cout<<"flags: "<<timeslice->flags()<<std::endl;
        // std::cout<<"num core ms: "<<timeslice->num_core_microslices()<<std::endl;
        // std::cout<<"num components: "<<timeslice->num_components()<<std::endl;
      }
    }
}