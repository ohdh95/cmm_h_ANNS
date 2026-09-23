#include "cmmh_query_nand.h"
#include <cassert>
#include <functional>
#include <iostream>

static void rejected(const std::function<void()> &fn)
{
    bool fail = false;
    try { fn(); } catch (const std::exception &) { fail = true; }
    assert(fail);
}

int main()
{
    using namespace diskann;
    QueryNandSnapshot a{10, 3, 100, 110, 0}, b{12, 3, 130, 140, 0};
    assert(query_nand_delta(a, b) == 2);
    auto bad = b; bad.generation++;
    rejected([&] { query_nand_delta(a, bad); });
    bad = b; bad.demand = 9;
    rejected([&] { query_nand_delta(a, bad); });
    bad = b; bad.begin_ns = 90;
    rejected([&] { query_nand_delta(a, bad); });
    bad = b; bad.clock_error = 5;
    rejected([&] { query_nand_delta(a, bad); });
    bad = b; bad.demand = UINT64_MAX;
    rejected([&] { query_nand_delta(a, bad); });
    rejected([] { CmmhQueryNand mmio("/tmp/resource0"); });
    char temp[] = "/tmp/exp43-query-nand-test-XXXXXX";
    const char *directory = ::mkdtemp(temp);
    assert(directory);
    const std::string path = std::string(directory) + "/query.csv";
    QueryNandSnapshot c{12, 3, 150, 160, 0}, d{19, 3, 180, 190, 0};
    const std::vector<QueryNandSample> rows{{a, b}, {c, d}};
    write_query_nand_csv(path, 300, rows, {42, 11});
    std::ifstream file(path);
    const std::string content((std::istreambuf_iterator<char>(file)), {});
    assert(content.find("cmmh-query-nand/v1,300,0,42,2,3,10,12,0,100,110,130,140") != std::string::npos);
    assert(content.find("cmmh-query-nand/v1,300,1,11,7,3,12,19,0,150,160,180,190") != std::string::npos);
    rejected([&] { write_query_nand_csv(path, 300, rows, {42, 11}); });
    rejected([&] { write_query_nand_csv(path, 300, rows, {42}); });
    ::unlink(path.c_str()); ::rmdir(directory);
    std::cout << "QUERY_NAND_UNIT_TESTS_PASS\n";
}
