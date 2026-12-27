#pragma once

#include "../account/account.hpp"
#include "../account/capabilities.hpp"
#include "../account/operator.hpp"
#include "../core/builtins.hpp"
#include "../core/reply.hpp"
#include "../strategy/atlc.hpp"
#include "../system/lock.hpp"
#include "./describe.hpp"

#include <algotradelib/version>

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#ifndef CMDATL_VERSION
#define CMDATL_VERSION "0.0.0.9000"
#endif

namespace cmdatl {

/**
 * @brief Whether a path names a regular file.
 * @param path The path.
 * @return Whether it does.
 */
inline bool regular_file(const std::string& path) {
  std::error_code ec;
  return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

/**
 * @brief `cmdatl env`: what cmdatl found, without secrets or the process environment.
 *
 * The operator's file is read once, and atlc and atlbroker are looked up in that same reading; always exit 0.
 * @return The reply.
 */
inline Reply env_reply() {
  Reply reply;
  reply.body_["cmdatl"] = CMDATL_VERSION;
  reply.body_["algotradelib"] = ATL_VERSION_STRING;
  const auto snapshot = load_operator_config();
  const auto atlc = find_atlc(&snapshot);
  const auto or_null = [](const std::string& text) {
    return text.empty() ? json::value(nullptr) : json::value(text);
  };
  const auto error_json = [](const ConfigError& error) {
    return json::object{
      {"code", error.code_},
      {"message", error.message_},
      {"line", error.line_ == 0 ? json::value(nullptr) : json::value(error.line_)},
      {"column", error.column_ == 0 ? json::value(nullptr) : json::value(error.column_)},
    };
  };
  const auto shown = [&or_null, &error_json](const Tool& tool, const char* minimum) {
    json::object found;
    found["requested"] = or_null(tool.requested_);
    found["path"] = or_null(tool.path_);
    found["source"] = or_null(tool.source_);
    found["version"] = or_null(tool.version_);
    found["minimum"] = minimum;
    found["ok"] = !tool.version_.empty() && at_least(tool.version_, minimum);
    if (tool.config_error_) {
      found["error"] = error_json(*tool.config_error_);
    }
    return found;
  };
  reply.body_["atlc"] = shown(atlc, MINIMUM_ATLC);
  reply.body_["atlbroker"] = shown(find_atlbroker(&snapshot), MINIMUM_ATLBROKER);
  json::object config;
  config["path"] = or_null(snapshot.path_);
  config["exists"] = regular_file(snapshot.path_);
  config["state"] = snapshot.state_name();
  if (snapshot.state_ != ConfigSnapshot::State::OK) {
    config["error"] = error_json(snapshot.error_);
  }
  reply.body_["config"] = std::move(config);
  if (snapshot.state_ != ConfigSnapshot::State::OK) {
    for (const char* key : {"account", "limits", "armed", "state_dir", "owner", "capabilities", "mock"}) {
      reply.body_[key] = nullptr;
    }
  } else {
    const auto& c = *snapshot.config_;
    reply.body_["account"] = json::object{{"broker", c.broker_}, {"env", c.env_}, {"number", c.number_}};
    json::object position;
    for (const auto& entry : c.limits_.position_) {
      if (!builtin::takes_fractions(c.broker_)) {
        position[entry.first] = entry.second;
      } else if (entry.second % FRACTION_PARTS == 0) {
        position[entry.first] = entry.second / FRACTION_PARTS;
      } else {
        position[entry.first] = fraction(entry.second).str();
      }
    }
    json::array symbols;
    for (const auto& symbol : c.limits_.symbols_) {
      symbols.push_back(json::value(symbol));
    }
    json::array phases;
    for (const auto& phase : c.limits_.phases_) {
      phases.push_back(json::value(phase));
    }
    reply.body_["limits"] = json::object{
      {"symbols", std::move(symbols)},
      {"position", std::move(position)},
      {"order_value", c.limits_.order_value_},
      {"daily_orders", c.limits_.daily_orders_},
      {"order_type", c.limits_.order_type_},
      {"collar", decimal_text(c.limits_.collar_)},
      {"phases", std::move(phases)},
      {"plan_ttl", c.limits_.plan_ttl_},
      {"portfolio_age", c.limits_.portfolio_age_},
    };
    auto& limits = reply.body_["limits"].as_object();
    if (c.limits_.budget_.empty()) {
      limits["budget"] = nullptr;
      limits["fees"] = nullptr;
    } else {
      limits["budget"] = c.limits_.budget_;
      const auto& f = *c.limits_.fees_;
      const auto optional_text = [](const std::string& text) {
        return text.empty() ? json::value(nullptr) : json::value(text);
      };
      limits["fees"] = json::object{
        {"commission_rate", f.commission_rate_},
        {"commission_minimum", f.commission_minimum_},
        {"institution_rate", optional_text(f.institution_rate_)},
        {"sell_tax_rate", optional_text(f.sell_tax_rate_)},
      };
    }
    json::array transfers;
    for (const auto& t : c.limits_.transfers_) {
      transfers.push_back(json::object{{"id", t.id_}, {"amount", t.amount_}, {"withdrawal", t.withdrawal_}});
    }
    limits["transfers"] = std::move(transfers);
    std::error_code ec;
    reply.body_["armed"] =
      json::object{{"path", c.armed_path()}, {"exists", std::filesystem::exists(c.armed_path(), ec)}};
    const auto dir = account_dir(c);
    reply.body_["state_dir"] = dir ? json::value(*dir) : json::value(nullptr);
    const auto owner = dir ? read_owner_record(*dir) : std::nullopt;
    reply.body_["owner"] = owner ? json::value(*owner) : json::value(nullptr);
    if (c.broker_ != "mock") {
      // A broker's capabilities are the library client's; the run reports what it reads.
      reply.body_["capabilities"] = nullptr;
      reply.body_["mock"] = nullptr;
    } else {
      reply.body_["capabilities"] = account_capabilities<AccountDesk::Session::Caps>(AccountDesk::simulated);
      // The account's market fills by the mock's own model: what it charges is that model's.
      const auto fills = algotradelib::mock::MarketSettings{}.fills_;
      const auto tax = fills.sell_tax() ? fills.sell_tax()->rate_ : algotradelib::Decimal64(0, 0);
      reply.body_["mock"] = json::object{
        {"bars", c.paper_.bars_},
        {"start", c.paper_.start_},
        {"cash", std::to_string(c.paper_.cash_)},
        {"costs",
          json::object{
            {"commission", decimal_text_of(fills.commission().stated_model().rate_)},
            {"sell_tax", decimal_text_of(tax)},
            {"slippage_ticks", fills.slippage().ticks_},
          }},
      };
    }
  }
  reply.body_["schema_version"] = SCHEMA_VERSION;
  json::array modes{"mock"};
  for (const auto& facts : builtin::FACTS) {
    if (facts.account_) {
      modes.emplace_back(json::string(facts.word_.data(), facts.word_.size()));
    }
  }
  reply.body_["modes"] = std::move(modes);
  return reply;
}

} // namespace cmdatl
