#pragma once
#include <filesystem>
namespace tdur::launcher {
bool pump_preparation_messages() noexcept;
bool prepare_direct_renderer(const std::filesystem::path& game,
                             void* parent) noexcept;
} // namespace tdur::launcher
