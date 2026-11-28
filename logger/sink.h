#ifndef LOGGER_SINK_H
#define LOGGER_SINK_H
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>

#include "../dry_core/dry_time.h"
#include "log_event.h"
#include "log_format.h"

namespace dry {
namespace logger {
// 基础日志落盘类。
class LogSink {
 public:
  using LogSinkPtr = std::shared_ptr<LogSink>;
  LogSink() = default;
  virtual ~LogSink() = default;
  virtual void Sink(const logger::LogEvent &log_event,
                    LoggerFormat::LoggerFormatPtr &log_format) = 0;
  virtual void Flush() = 0;
};

// 文件滚动与保留策略。
// 时间滚动是主轴（文件名带小时），大小和总量只是兜底；任意一项为 0 表示不限制。
struct FileSinkOptions {
  // 单文件上限。默认 1GB：高流量下也基本能保持「一小时一个文件」，
  // 同时防止进程异常时单个文件无限增长。
  uint64_t max_size = 1024ull * 1024 * 1024;
  // 时间滚动间隔，默认 1 小时
  std::chrono::system_clock::duration rotate_interval = std::chrono::hours(1);
  // 保留时长，默认 7 天；超过就删最旧的文件
  std::chrono::system_clock::duration max_history = std::chrono::hours(24 * 7);
  // 目录内日志总字节上限，默认 32GB；超过就从最旧的开始删
  uint64_t total_size_cap = 32ull * 1024 * 1024 * 1024;
  // 启动时清理上次运行留下的过期文件（glog 的 EnableLogCleaner、
  // logback 的 cleanHistoryOnStart 同理）
  bool clean_history_on_start = true;
};

// 按时间和大小滚动，并按保留时长与总量清理旧文件。
// 文件名：YYYYMMDDHH-<序号>.Log，序号补零到 3 位，保证字典序与时间序一致。
class FileSink : public LogSink {
 public:
  explicit FileSink(std::string file_path, FileSinkOptions options = {});
  void Sink(const logger::LogEvent &log_event, LoggerFormat::LoggerFormatPtr &log_format) override;
  void Flush() override;

 private:
  void Rotate();
  void OpenNewFile();
  // 删除超出保留时长或总量的旧文件；不会删当前正在写的文件
  void PruneOldFiles();
  // 文件名是否符合本 sink 的命名
  static bool MatchFileName(const std::string &name);

 private:
  std::string m_file_path;
  uint32_t m_no{0};
  FileSinkOptions m_options;
  std::chrono::system_clock::time_point m_next_start;

  std::ofstream m_ofs;         // 当前文件
  std::string m_current_file;  // 当前文件名，清理时跳过
  // 目录内除当前文件外的总字节数，用于写日志时估算总量
  uint64_t m_dir_total_bytes{0};
  // 上次清理时间：按保留时长删除不能只依赖滚动触发，否则过期文件会滞留
  // 一整个滚动周期（默认一小时）。这里最多每分钟扫一次目录。
  std::chrono::system_clock::time_point m_last_prune{};
};

class StdoutSink : public LogSink {
 public:
  void Sink(const logger::LogEvent &log_event, LoggerFormat::LoggerFormatPtr &log_format) override;
  void Flush() override;
};
}  // namespace logger
}  // namespace dry

#endif
