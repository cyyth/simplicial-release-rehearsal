// The station module's test station (#256): an ordinary C++ station, built natively as a program and, unchanged, as
// station.wasm (scripts/build_station_module.sh), which engine/tests/module-host drives through the station ABI.
#include <paperboat/sdk.hpp>

#include "domain/probe.hpp"
#include "domain/tank.hpp"

int main(int argc, char** argv) {
  static const paperboat::Registry registry = [] {
    paperboat::Registry r = paperboat::builtins();
    tanks::add_blocks(r);
    probes::add_blocks(r);
    return r;
  }();
  static const paperboat::Catalog catalog = paperboat::load_descriptor_file(PAPERBOAT_DESCRIPTOR, registry);
  return paperboat::main({.engine = "module-station", .catalog = &catalog, .run = {.dt = 0.01, .duration = 1.0}}, argc,
                         argv, 8791);
}
