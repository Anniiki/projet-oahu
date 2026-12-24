#include "tdur/render/d3d9sm2/cache.hpp"
#include <algorithm>
#include <iostream>

namespace {
namespace fs = std::filesystem;
int usage() {
    std::cerr << "usage: tdur_sm2_cache --game <exe> --cache <directory> "
                 "[--dxc <directory>] [--jobs <n>] [--shadows] [--indexed] "
                 "[--fxc] [--retail] [--no-compile]\n";
    return 2;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    fs::path game;
    fs::path cache;
    std::optional<fs::path> dxc_dir;
    unsigned int jobs = 4;
    bool shadows = false, indexed = false;
    bool compile = true, retail = false, fxc = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--game" && i + 1 < argc) {
            game = argv[++i];
        } else if (a == L"--cache" && i + 1 < argc) {
            cache = argv[++i];
        } else if (a == L"--dxc" && i + 1 < argc) {
            dxc_dir = fs::path(argv[++i]);
        } else if (a == L"--jobs" && i + 1 < argc) {
            try {
                jobs = static_cast<unsigned int>(
                    std::clamp(std::stoul(argv[++i]), 1UL, 16UL));
            } catch (const std::exception&) {
                return usage();
            }
        } else if (a == L"--shadows") {
            shadows = true;
        } else if (a == L"--indexed") {
            indexed = true;
        } else if (a == L"--fxc") {
            fxc = true;
        } else if (a == L"--retail") {
            retail = true;
        } else if (a == L"--no-compile") {
            compile = false;
        } else {
            return usage();
        }
    }
    if (game.empty() || cache.empty()) {
        return usage();
    }
    tdur::render::d3d9sm2::CacheJob job;
    job.game = game;
    job.cache = cache;
    job.dxc_dir = dxc_dir;
    job.jobs = jobs;
    job.shadows = shadows;
    job.indexed = indexed;
    job.retail = retail;
    job.fxc = fxc;
    job.compile = compile;
    const auto r = tdur::render::d3d9sm2::prepare_cache(job);
    std::cout << "done=" << r.done << " total=" << r.total << " fast=" << r.fast
              << " reused=" << r.reused << " generated=" << r.generated << '\n';
    if (!r)
        std::cerr << r.message << '\n';
    return r                                                          ? 0
           : r.error == tdur::render::d3d9sm2::CacheError::incomplete ? 1
                                                                      : 2;
}
