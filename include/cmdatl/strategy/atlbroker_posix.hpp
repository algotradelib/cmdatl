#pragma once

// Generating a spec's header on macOS and Linux, included by atlbroker.hpp.

#include <fcntl.h>
#include <stdlib.h>

namespace cmdatl {

inline std::optional<Reply> generate_spec(
  const std::string& atlbroker, const std::string& written, const std::string& bytes, auth::UserBroker& out
) {
  const auto root = cache_folder("specs");
  if (!root || make_private_folders(*root) != 0) {
    return error_reply(Exit::FAILED, "cache.unavailable", "cmdatl's cache folder for specs cannot be made");
  }
  std::string pattern = *root + "/spec-XXXXXX";
  if (::mkdtemp(pattern.data()) == nullptr) {
    return error_reply(Exit::FAILED, "cache.unavailable", "a folder cannot be made in " + *root);
  }
  struct Removed {
    std::filesystem::path dir_;
    ~Removed() {
      std::error_code ec;
      std::filesystem::remove_all(dir_, ec);
    }
  } removed{pattern};
  const auto at = [&pattern](const char* name) {
    return pattern + "/" + name;
  };
  {
    ScopedFd fd(open_lifted(at("spec.toml").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    std::size_t done = 0;
    if (fd.get() < 0 || write_whole(fd.get(), bytes.data(), bytes.size(), done) != 0) {
      return error_reply(Exit::FAILED, "cache.unavailable", at("spec.toml") + " cannot be written");
    }
  }
  const auto ran = run_child(
    {atlbroker, "build", "--cmdatl", "--namespace", "cmdatl_generated", "--info", at("info.json"), "--source-name",
      written, "-o", at("adapter.hpp"), at("spec.toml")},
    [](const std::string&) {}, nullptr, -1, [](const std::string&) {}
  );
  if (ran.kind_ == ChildResult::Kind::INTERRUPTED) {
    return interrupted_reply("atlbroker");
  }
  if (ran.kind_ == ChildResult::Kind::FINISHED && !ran.signaled_ && ran.code_ == 1) {
    return atlc_failure(
      Exit::FAILED, "adapter.invalid", "atlbroker refused the spec " + written + " (its diagnostics are in stderr)",
      ran, "the operator fixes the spec; atlbroker check shows each problem"
    );
  }
  if (ran.kind_ != ChildResult::Kind::FINISHED || ran.signaled_ || ran.code_ != 0) {
    return atlc_failure(
      Exit::FAILED, "atlbroker.failed", "atlbroker build: " + ending_of(ran, "atlbroker"), ran,
      "check atlbroker with cmdatl env"
    );
  }
  const auto read_back = [](const std::string& path, std::size_t limit, std::string& text) {
    ScopedFd fd(open_lifted(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    return fd.get() >= 0 && read_whole(fd.get(), limit, text).status_ == FileRead::Status::OK;
  };
  std::string header;
  std::string info;
  if (
    !read_back(at("adapter.hpp"), static_cast<std::size_t>(auth::MAX_ADAPTER_BYTES), header) ||
    !read_back(at("info.json"), MAX_SPEC_INFO_BYTES, info)
  ) {
    return error_reply(
      Exit::FAILED, "atlbroker.failed", "atlbroker build wrote no header or info cmdatl can read",
      "check atlbroker with cmdatl env"
    );
  }
  if (auto refused = read_spec_info(info, written, out)) {
    return refused;
  }
  out.snapshot_.files_.emplace_back("adapter.hpp", std::move(header));
  return std::nullopt;
}

} // namespace cmdatl
