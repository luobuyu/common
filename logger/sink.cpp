#include "sink.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <vector>

namespace dry {
namespace logger {
namespace {}  // namespace

FileSink::FileSink(std::string file_path, FileSinkOptions options)
    : m_file_path(std::move(file_path)),
      m_options(std::move(options)),
      m_next_start(std::chrono::system_clock::now() + m_options.rotate_interval),
      m_last_prune(std::chrono::system_clock::now()) {
  // 上次运行留下的旧文件也要按同一套策略清理
  if (m_options.clean_history_on_start) {
    PruneOldFiles();
  }
}

void FileSink::Sink(const logger::LogEvent &log_event, LoggerFormat::LoggerFormatPtr &log_format) {
  bool create_new_file = !m_ofs.is_open();
  // 如果超过了时间周期
  if (log_event.timestamp >= m_next_start) {
    // 直接计算需要跳过的周期数，O(1) 定位到当前所在的周期
    // 避免程序暂停后恢复时频繁创建空文件
    auto elapsed = log_event.timestamp - m_next_start;
    auto periods = elapsed / m_options.rotate_interval + 1;
    m_next_start += periods * m_options.rotate_interval;
    m_no = 0;
    create_new_file = true;
  }
  if (create_new_file) {
    OpenNewFile();
  }

  const auto pos = m_ofs.tellp();
  const uint64_t current = pos > 0 ? static_cast<uint64_t>(pos) : 0;
  // 单文件上限：正常流量下不会触发，只是安全阀
  if (m_options.max_size > 0 && current >= m_options.max_size) {
    Rotate();
  } else if (m_options.total_size_cap > 0 &&
             m_dir_total_bytes + current > m_options.total_size_cap) {
    // 总量兜底：目录其它文件加当前文件已经超限，立刻切文件并清理，
    // 避免要等一小时才释放空间
    Rotate();
  }

  // 保留时长不能只靠滚动时清理：默认一小时才滚一次，过期文件会滞留。
  // 这里最多每分钟扫一次目录，成本可以忽略。
  const auto now = log_event.timestamp;
  if (now - m_last_prune >= std::chrono::minutes(1)) {
    PruneOldFiles();
  }

  log_format->Format(m_ofs, log_event);
}

void FileSink::Rotate() {
  ++m_no;
  OpenNewFile();
}

void FileSink::OpenNewFile() {
  if (m_ofs.is_open()) {
    m_ofs.flush();
    m_ofs.close();
  }
  std::string date = dry::GetTime(m_next_start - m_options.rotate_interval, "%Y%m%d%H");
  char index[8] = {0};
  std::snprintf(index, sizeof(index), "%03u", m_no);
  std::filesystem::path file_name = date + "-" + index + ".Log";
  std::filesystem::path file_full_name = m_file_path / file_name;
  // 确保日志目录存在
  std::filesystem::create_directories(m_file_path);
  m_current_file = file_name.string();
  m_ofs.open(file_full_name, std::ios::app);
  if (!m_ofs.is_open()) {
    std::cerr << "fail to open " << file_full_name << ", abort!" << std::endl;
    std::abort();
  }
  // 每次滚动后按保留策略清理，并重新统计目录占用
  PruneOldFiles();
}

bool FileSink::MatchFileName(const std::string &name) {
  // YYYYMMDDHH-NNN.Log == 10 + 1 + 3 + 4 个字符
  if (name.size() != 18 || name[10] != '-' || name.compare(14, 4, ".Log") != 0) {
    return false;
  }
  const auto is_digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
  return std::all_of(name.begin(), name.begin() + 10, is_digit) &&
         std::all_of(name.begin() + 11, name.begin() + 14, is_digit);
}

void FileSink::PruneOldFiles() {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::exists(m_file_path, ec)) {
    return;
  }

  struct Entry {
    fs::path path;
    fs::file_time_type write_time;
    uint64_t size;
  };
  std::vector<Entry> files;
  for (auto it = fs::directory_iterator(m_file_path, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) {
      continue;
    }
    const std::string name = it->path().filename().string();
    if (!MatchFileName(name)) {
      continue;
    }
    uint64_t size = it->file_size(ec);
    if (ec) {
      continue;
    }
    files.push_back({it->path(), it->last_write_time(ec), size});
  }
  if (files.empty()) {
    m_dir_total_bytes = 0;
    return;
  }

  std::sort(files.begin(), files.end(), [](const Entry &a, const Entry &b) {
    return a.write_time < b.write_time;  // 最旧的在前
  });

  uint64_t total = 0;  // 除当前文件外的总量
  for (const auto &f : files) {
    if (f.path.filename().string() == m_current_file) {
      continue;
    }
    total += f.size;
  }
  // 直接用文件时钟比较，避免 system_clock / file_time_type 之间
  // C++17 没有标准换算的麻烦（C++20 才有 clock_cast）
  const auto cutoff =
      std::filesystem::file_time_type::clock::now() -
      std::chrono::duration_cast<std::filesystem::file_time_type::duration>(m_options.max_history);
  for (const auto &f : files) {
    if (f.path.filename().string() == m_current_file) {
      continue;  // 永远不删正在写的文件
    }
    bool too_old = false;
    if (m_options.max_history.count() > 0) {
      too_old = f.write_time < cutoff;
    }
    bool over_cap = m_options.total_size_cap > 0 && total > m_options.total_size_cap;
    if (!too_old && !over_cap) {
      continue;
    }
    std::error_code rm_ec;
    if (fs::remove(f.path, rm_ec) && !rm_ec) {
      total -= f.size;
    }
  }
  m_dir_total_bytes = total;
  m_last_prune = std::chrono::system_clock::now();
}

void FileSink::Flush() {
  m_ofs.flush();
}

void StdoutSink::Sink(const logger::LogEvent &log_event,
                      LoggerFormat::LoggerFormatPtr &log_format) {
  log_format->Format(std::cout, log_event);
}

void StdoutSink::Flush() {
  std::cout.flush();
}
};  // namespace logger
}  // namespace dry
