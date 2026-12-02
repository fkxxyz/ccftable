// The codec: round trips of every word, refusals of every rule, the conformance corpus and hostile input.

#include "codec_bench.hpp"
#include "codec_corpus.hpp"

using namespace ccf;
using namespace ccf::test;

int main()
{
    if (const char *directory = std::getenv("CCF_BENCH"))
    {
        bench(directory);
        return 0;
    }
    case_values();
    case_grid_groups();
    case_anchors();
    case_size_class();
    case_rank_and_direct();
    case_book();
    case_wrapping();
    case_multiplier_isolated();
    case_negative_tans_frames();
    case_negative_planes_frames();
    case_negative_zstd();
    case_negative_model();
    case_negative_declarations();
    case_corpus("spec/conformance");
    case_hostile("spec/conformance");
    if (failures == 0)
        std::printf("codec_test: ok\n");
    return failures == 0 ? 0 : 1;
}
