#pragma once

#include "../account/market.hpp"
#include "../auth/user_brokers.hpp"
#include "../core/options.hpp"
#include "../core/reply.hpp"
#include "../system/files.hpp"
#include "../system/process.hpp"
#include "./strategy.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>

namespace cmdatl {

inline constexpr std::size_t MAX_SPEC_INFO_BYTES = 64u << 10;

/** @brief `kr`, `us`, `crypto` or `crypto-usdt` for the `info.market` that is cmdatl's, or empty. */
inline std::string spec_market_word(const boost::json::object& market) {
  const auto clock = [](std::chrono::minutes at, bool sign) {
    const auto minutes = at.count() < 0 ? -at.count() : at.count();
    char text[8];
    std::snprintf(text, sizeof text, "%02d:%02d", static_cast<int>(minutes / 60), static_cast<int>(minutes % 60));
    return (sign ? std::string(at.count() < 0 ? "-" : "+") : std::string()) + text;
  };
  for (const char* word : {"kr", "us", "crypto", "crypto-usdt"}) {
    const auto ours = market_of_word(word);
    const boost::json::object expected{
      {"country", ours.country_ == algotradelib::Country::US ? "US" : "KR"},
      {"venue", algotradelib::venue_name(ours.venue_)},
      {"currency", ours.currency_.str()},
      {"open", clock(ours.window_.open_, false)},
      {"close", clock(ours.window_.close_, false)},
      {"utc_offset", clock(ours.window_.utc_offset_, true)},
    };
    if (expected == market) {
      return word;
    }
  }
  return {};
}

inline std::optional<Reply> read_spec_info(const std::string& text, const std::string& written, auth::UserBroker& out) {
  const auto invalid = [&written](const std::string& why) {
    return error_reply(
      Exit::FAILED, "adapter.invalid", "the spec " + written + ": " + why, "the operator fixes the spec"
    );
  };
  try {
    const auto info = boost::json::parse(text).as_object();
    auto& entry = out.entry_;
    entry.display_ = std::string(info.at("name").as_string());
    const auto& environments = info.at("environments").as_array();
    const auto has = [&environments](const char* env) {
      return std::find(environments.begin(), environments.end(), boost::json::value(env)) != environments.end();
    };
    entry.has_demo_ = has("demo");
    entry.has_real_ = has("real");
    out.demo_needs_real_market_data_ = info.at("demo_needs_real_market_data").as_bool();
    entry.names_account_ = true;
    for (const auto& row : info.at("login").as_array()) {
      const auto& field = row.as_object();
      auth::BrokerField one;
      one.json_ = std::string(field.at("name").as_string());
      if (one.json_ == "demo") {
        return invalid("its login field demo is the login's environment to cmdatl");
      }
      one.prompt_ = one.json_ + ": ";
      one.secret_ = field.at("secret").as_bool();
      if (const auto* value = field.if_contains("default")) {
        one.default_ = std::string(value->as_string());
      } else {
        one.optional_ = field.at("optional").as_bool();
      }
      if (const auto* names = field.if_contains("variables")) {
        const auto named = [names](const char* env) {
          const auto* name = names->as_object().if_contains(env);
          return name == nullptr ? std::string() : std::string(name->as_string());
        };
        one.real_variable_ = named("real");
        one.demo_variable_ = named("demo");
      }
      if (one.json_ == brokers::ACCOUNT_NUMBER_KEY && (one.secret_ || one.optional_)) {
        return invalid(
          "its login field account_number names the account to cmdatl: it is not secret, nor optional without a default"
        );
      }
      entry.names_account_ = entry.names_account_ && one.json_ != brokers::ACCOUNT_NUMBER_KEY;
      entry.fields_.push_back(std::move(one));
    }
    out.options_.clear();
    for (const auto& row : info.at("options").as_array()) {
      const auto& option = row.as_object();
      options::Declared declared;
      declared.name_ = std::string(option.at("name").as_string());
      for (const auto& field : entry.fields_) {
        if (field.json_ == declared.name_) {
          return invalid("its option " + declared.name_ + " is a login field: a credential is never an option");
        }
      }
      const auto type = std::find(
        std::begin(options::TYPE_NAMES), std::end(options::TYPE_NAMES), std::string(option.at("type").as_string())
      );
      if (type == std::end(options::TYPE_NAMES)) {
        throw std::invalid_argument("type");
      }
      declared.type_ = static_cast<options::Type>(type - std::begin(options::TYPE_NAMES));
      declared.required_ = option.at("required").as_bool();
      if (const auto* choices = option.if_contains("choices")) {
        declared.choices_.assign(choices->as_array().begin(), choices->as_array().end());
      }
      out.options_.push_back(std::move(declared));
    }
    out.market_ = spec_market_word(info.at("market").as_object());
  } catch (const std::exception&) {
    return error_reply(
      Exit::FAILED, "atlbroker.failed", "atlbroker's info for " + written + " is not what cmdatl reads",
      "check atlbroker with cmdatl env"
    );
  }
  return std::nullopt;
}

} // namespace cmdatl

#if defined(_WIN32)
#include "./atlbroker_windows.hpp"
#else
#include "./atlbroker_posix.hpp"
#endif

namespace cmdatl {

/** @brief Generates a named spec's header with atlbroker, found as atlc is; `snapshot` is kept by reference. */
inline auth::SpecReader spec_reader(const ConfigSnapshot* snapshot = nullptr) {
  return [snapshot](const std::string& written, const std::string& bytes, auth::UserBroker& out) {
    std::optional<ConfigSnapshot> loaded;
    const ConfigSnapshot* config = snapshot;
    if (config == nullptr && !variable("CMDATL_ATLBROKER")) {
      loaded = load_operator_config();
      config = &*loaded;
    }
    const auto tool = find_atlbroker(config);
    if (tool.config_error_) {
      auto reply = config_reply(*config);
      reply.body_["error"].as_object()["code"] = tool.config_error_->code_;
      return std::optional<Reply>(std::move(reply));
    }
    if (interrupted()) {
      return std::optional<Reply>(interrupted_reply("atlbroker"));
    }
    if (tool.path_.empty() || tool.version_.empty()) {
      std::string where = tool.path_ + " did not answer --version";
      if (tool.path_.empty()) {
        where = tool.requested_.empty() ?
          "atlbroker was not found on PATH" :
          "CMDATL_ATLBROKER names " + tool.requested_ + ", which was not found on PATH";
      }
      return std::optional<Reply>(error_reply(
        Exit::FAILED, "atlbroker.missing", where,
        "install atlbroker, or name it with CMDATL_ATLBROKER; cmdatl env shows what was found"
      ));
    }
    return generate_spec(tool.path_, written, bytes, out);
  };
}

} // namespace cmdatl
