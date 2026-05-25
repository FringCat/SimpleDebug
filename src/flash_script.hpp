#pragma once

#include "project.hpp"

#include <filesystem>
#include <string>

namespace md {

/** 按工程选项生成 J-Link Commander 脚本（相对 repo_root 的路径）。 */
bool write_flash_script(const Project& proj, const std::filesystem::path& repo_root,
                        const std::filesystem::path& out_script, std::string& err);

}  // namespace md
