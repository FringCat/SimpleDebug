#pragma once

#include <filesystem>
#include <string>

namespace md {

enum class FilePickResult { Selected, Cancelled, Failed };

FilePickResult pick_hex_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root = {});
FilePickResult pick_elf_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root = {});

std::string path_for_project(const std::filesystem::path& path,
                             const std::filesystem::path& repo_root);

}  // namespace md
