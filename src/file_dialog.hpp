#pragma once

#include <filesystem>
#include <string>

namespace md {

enum class FilePickResult { Selected, Cancelled, Failed };

// current 是输入框里现有的路径：非空时对话框直接打开它所在目录，
// 空的时候才退回到工程目录（不是程序自己的 build 目录）。
FilePickResult pick_hex_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root = {},
                             const std::filesystem::path& current = {},
                             const char* title = nullptr);
FilePickResult pick_elf_file(std::filesystem::path& out, std::string& err,
                             const std::filesystem::path& repo_root = {},
                             const std::filesystem::path& current = {},
                             const char* title = nullptr);

// 「另存为」。返回 true 表示用户确认了路径（此时 out 已填好，文件不一定存在）；
// 取消或失败返回 false，err 里是原因（取消时为空）。
bool save_text_file_dialog(std::filesystem::path& out, const char* default_name,
                           const std::filesystem::path& base_dir, const char* title,
                           const char* pattern, const char* ext, const char* filter_desc);

std::string path_for_project(const std::filesystem::path& path,
                             const std::filesystem::path& repo_root);

}  // namespace md
