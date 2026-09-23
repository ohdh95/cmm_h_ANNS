#include "cmmh_beam_sweep.h"
#include "cmmh_cell_protocol.h"
#include <cassert>
#include <iostream>
#include <sstream>

int main()
{
    const std::vector<uint32_t> widths{1, 2, 4, 8};
    const std::vector<uint32_t> lists{50, 100, 150, 200, 250, 300, 350, 400};
    const auto passes = diskann::make_cmmh_beam_passes(widths, lists, 0);
    assert(passes.size() == 32);
    for (size_t i = 0; i < passes.size(); ++i)
    {
        assert(passes[i].beamwidth == widths[i / 8]);
        assert(passes[i].search_l == lists[i % 8]);
    }
    assert(diskann::cmmh_beam_output_prefix("/results", passes[21]) == "/results/W4/L300/search");
    for (const auto &bad : std::vector<std::vector<uint32_t>>{{0, 2, 4, 8}, {1, 1, 4, 8}, {8, 4, 2, 1}, {1, 2, 4}})
    {
        bool rejected = false;
        try { diskann::make_cmmh_beam_passes(bad, lists, 2); }
        catch (const std::invalid_argument &) { rejected = true; }
        assert(rejected);
    }
    const auto legacy = diskann::make_cmmh_beam_passes({}, {10, 20}, 0);
    assert(legacy.size() == 2 && legacy[0].beamwidth == 0 && legacy[1].search_l == 20);
    std::istringstream commands("EXP33_GO_L identity-W4 300\nEXP33_ACK_L identity-W4 300\n");
    std::ostringstream output;
    diskann::exp33_l_ready_go_gate("identity-W4", "cmmh", 300, commands, output, 4);
    diskann::exp33_l_measured_ack_gate("identity-W4", "cmmh", 300, commands, output, 4);
    assert(output.str().find("EXP33_L_READY cell=identity-W4 backend=cmmh l=300 w=4 ") != std::string::npos);
    assert(output.str().find("EXP33_L_MEASURED cell=identity-W4 backend=cmmh l=300 w=4 ") != std::string::npos);
    std::istringstream old_commands("EXP33_GO_L A 50\n");
    std::ostringstream old_output;
    diskann::exp33_l_ready_go_gate("A", "cmmh", 50, old_commands, old_output);
    assert(old_output.str() == "EXP33_L_READY cell=A backend=cmmh l=50 expected_go=\"EXP33_GO_L A 50\" wait_for_go=1\nEXP33_GO_L cell=A backend=cmmh l=50 source=controller\n");
    bool wrong_width_rejected = false;
    try
    {
        std::istringstream wrong("EXP33_GO_L identity-W2 300\n");
        diskann::exp33_l_ready_go_gate("identity-W4", "cmmh", 300, wrong, output, 4);
    }
    catch (const std::invalid_argument &) { wrong_width_rejected = true; }
    assert(wrong_width_rejected);
    std::cout << "EXP42 beam schedule and gates PASS\n";
}
