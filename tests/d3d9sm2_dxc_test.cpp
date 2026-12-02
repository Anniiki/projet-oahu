// Compiles the HLSL translated from the synthetic programs with the DXC of
// the workstation. Exit code 77 (skipped) when no DXC is installed.

#include "fixtures/d3d9sm2_programs.hpp"
#include "tdur/render/d3d9sm2/dxc_compiler.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace sm2 = tdur::render::d3d9sm2;
namespace fx = tdur::test::sm2;

std::size_t checks = 0;
std::size_t failures = 0;

void check(bool passed, std::string_view description) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

void compile(
    const sm2::DxcCompiler& dxc, const fx::Tokens& tokens,
    std::string_view name,
    const std::vector<std::pair<std::string, std::string>>& defines = {}) {
    auto program = sm2::parse_program(tokens);
    check(program.has_value(), std::string(name) + " parses");
    if (!program) {
        return;
    }
    auto t = sm2::translate_to_hlsl(*program);
    check(t.has_value(), std::string(name) + " translates");
    if (!t) {
        return;
    }
    auto blob = dxc.compile(t->hlsl, t->target, defines);
    check(blob.has_value(), std::string(name) + " compiles with DXC");
    if (!blob) {
        std::cerr << blob.error() << '\n' << t->hlsl << '\n';
        return;
    }
    check(sm2::dxil_container_signed(*blob),
          std::string(name) + " DXIL is signed by dxil.dll");
}

} // namespace

int main() {
    const auto directory = sm2::find_windows_kit_dxc();
    if (!directory) {
        std::cout << "SKIP: no DXC in the Windows Kits\n";
        return 77;
    }
    auto dxc = sm2::DxcCompiler::load(*directory);
    if (!dxc) {
        std::cerr << "FAIL: " << dxc.error() << '\n';
        return 1;
    }
    std::cout << "DXC: " << directory->string() << '\n';
    compile(*dxc, fx::vertex_transform_vs20(), "vs_2_0 transform");
    compile(*dxc, fx::vertex_transform_vs20(), "vs_2_0 clip planes",
            {{"D3D9_CLIP_PLANES", "1"}});
    compile(*dxc, fx::skinned_vs20(), "skinned vs_2_0");
    compile(*dxc, fx::textured_ps20(), "ps_2_0 textured");
    compile(*dxc, fx::textured_ps20(), "ps_2_0 alpha test",
            {{"D3D9_ALPHA_TEST", "1"}});
    compile(*dxc, fx::textured_ps20(), "ps_2_0 shadow comparison",
            {{"D3D9_SHADOW_SAMPLERS", "1"}});
    compile(*dxc, fx::arithmetic_ps2x(), "ps_2_x arithmetic");
    compile(*dxc, fx::arithmetic_ps2x(), "ps_2_x shadow comparison",
            {{"D3D9_SHADOW_SAMPLERS", "1"}});
    compile(*dxc, fx::relative_vs11(), "vs_1_1 relative");
    compile(*dxc, fx::passthrough_vs30(), "vs_3_0");
    compile(*dxc, fx::passthrough_vs30(), "vs_3_0 clip planes",
            {{"D3D9_CLIP_PLANES", "1"}});
    compile(*dxc, fx::screen_ps30(), "ps_3_0");
    compile(*dxc, fx::screen_ps30(), "ps_3_0 alpha test",
            {{"D3D9_ALPHA_TEST", "1"}});

    // Malformed HLSL reports the DXC diagnostic instead of a blob.
    auto bad =
        dxc->compile("float4 main() : SV_Target { return x; }", "ps_6_0");
    check(!bad.has_value() && bad.error().find("error") != std::string::npos,
          "DXC errors are reported");
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
