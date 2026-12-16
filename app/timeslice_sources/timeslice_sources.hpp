#include <chrono>
#include <iostream>

// System dependent header files:
#include <sysexits.h>

// Boost Library header files:
#include <boost/program_options.hpp>
#include <tuple>

// Flesnet Library header files:
#include "lib/fles_ipc/MicrosliceOutputArchive.hpp"
#include "lib/fles_ipc/TimesliceAutoSource.hpp"

class ParametersException : public std::runtime_error {
public:
  explicit ParametersException(const std::string& what_arg = "")
      : std::runtime_error(what_arg) {}
};

struct timeslice_sources_options {
  timeslice_sources_options(int argc, char* argv[]) { parse_options(argc, argv); }
  void parse_options(int argc, char* argv[]);

  std::vector<std::string> inputs;
  std::vector<std::string> input_files;
  bool check_sink;
  std::vector<std::string> output_uris;
  //std::string output;
};

class timeslice_sources_class{

    public:
        void Application(const std::vector<std::string>& inputs,const bool check_sink, 
                         const std::vector<std::string>& input_files, const std::vector<std::string>& output_uris);
            static boost::program_options::options_description
            optionsDescription();
};