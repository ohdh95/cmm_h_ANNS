#include "fixed_record_layout_map.h"
#include <cassert>
#include <iostream>
#include <stdexcept>

int main(int argc, char **argv) {
    assert(argc == 2);
    diskann::FixedRecordLayoutMap map;
    map.load(argv[1]);
    map.validate_index_geometry(16, 512, 8, 4096);
    assert(map.node_count() == 16 && map.page_count() == 2);
    for (unsigned i = 0; i != 16; ++i) {
        assert(map.physical_slot(i) == i);
        assert(map.physical_byte_offset(i) == 4096 + i * 512);
    }
    bool rejected = false;
    try { map.validate_index_geometry(16, 256, 16, 4096); }
    catch (const std::invalid_argument &) { rejected = true; }
    assert(rejected);
    rejected = false;
    try { map.physical_slot(16); }
    catch (const std::out_of_range &) { rejected = true; }
    assert(rejected);
    std::cout << "DEEP_LAYOUT_MAP_TEST_PASS\n";
}
