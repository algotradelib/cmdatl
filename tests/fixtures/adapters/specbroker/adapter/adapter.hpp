#pragma once

// A spec's generated header for tests: atlbroker's contract (`connect(login, options, env)`, naming no account) over
// the library's mock broker, on an empty market of its own. `connect` throws when the login's `env` is not the one
// given, so a run shows which it was handed.

#include <algotradelib/mock>

#include <boost/json.hpp>

#include <memory>
#include <stdexcept>
#include <string>

namespace cmdatl_adapter {

using Client = algotradelib::mock::MockClient;

struct Connection {
  std::shared_ptr<Client> client_;
  algotradelib::mock::MockAccount account_;
  std::string account_id_;
  bool demo_{false};
};

inline Connection connect(const std::string& login, const std::string& options, const std::string& env = "demo") {
  static algotradelib::mock::Market market({}, algotradelib::mock::MarketSettings{});
  static_cast<void>(boost::json::parse(options));
  if (boost::json::parse(login).as_object().at("env").as_string() != env) {
    throw std::runtime_error("another environment");
  }
  Connection connection;
  connection.client_ = std::make_shared<Client>(market);
  connection.demo_ = env == "demo";
  return connection;
}

} // namespace cmdatl_adapter
