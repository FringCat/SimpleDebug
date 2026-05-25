#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace md {

struct JLinkDeviceEntry {
  std::string vendor;
  std::string name;
  std::string core;
};

class JLinkDeviceDatabase {
public:
  bool empty() const { return entries_.empty(); }
  std::size_t size() const { return entries_.size(); }
  const std::vector<JLinkDeviceEntry>& entries() const { return entries_; }
  const std::vector<int>& filtered_indices() const { return filtered_; }

  bool load_cache(const std::filesystem::path& path, std::string& err);
  bool export_from_jlink(const std::filesystem::path& cache_path, std::string& err);

  void set_filter(const std::string& needle);
  void sort_entries();

  static std::filesystem::path default_cache_path(const std::filesystem::path& repo_root);

private:
  std::vector<JLinkDeviceEntry> entries_;
  std::vector<int> filtered_;
  std::string filter_;
};

}  // namespace md
