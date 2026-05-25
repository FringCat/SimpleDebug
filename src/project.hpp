#pragma once

#include <filesystem>
#include <string>

namespace md {

inline constexpr const char* kProjectExtension = ".sdebug";
inline constexpr const char* kDefaultProjectFile = "project.sdebug";

struct Project {
  std::string device = "STM32G474CE";
  int speed_khz = 4000;
  std::filesystem::path hex;
  std::filesystem::path elf;
  std::filesystem::path script;
  bool flash_erase = true;
  bool flash_verify = true;
  bool flash_run = true;
};

void project_set_defaults(Project& p, const std::filesystem::path& repo_root);

bool load_project(const std::filesystem::path& path, Project& out, std::string& err);
bool save_project(const std::filesystem::path& path, const Project& proj,
                  std::string& err);

/** 相对路径按仓库根目录展开；绝对路径原样返回。 */
std::filesystem::path resolve_project_path(const std::filesystem::path& repo_root,
                                           const std::filesystem::path& p);

/** 默认工程路径；若仅有旧版 motorcore.motorproj 则仍指向该文件。 */
std::filesystem::path default_project_path(const std::filesystem::path& repo_root);

}  // namespace md
