// Logins from environment variables (CMDATL_AUTH_ENV). Its own executable: the second case changes the
// environment. Every value is fake; nothing reaches a broker.

#include <cmdatl/auth/env_store.hpp>
#include <cmdatl/strategy/runs.hpp>

#include <algotradelib/builtin_brokers>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace atl = algotradelib;
namespace auth = cmdatl::auth;

/** @brief Sets cmdatl's variables to these values, every other one unset; returns them as taken. */
auth::EnvLogins set_variables(const std::map<std::string, std::string>& values) {
  for (const auto& broker : auth::brokers()) {
    for (const auto& name : broker.env_vars_) {
      ::unsetenv(name.c_str());
    }
  }
  for (const auto& [name, value] : values) {
    ::setenv(name.c_str(), value.c_str(), 1);
  }
  return values;
}

/** @brief A login's document from the store, or empty. */
std::string document_of(const auth::EnvLogins& values, const std::string& name) {
  return auth::EnvStore(values).get(name).value_;
}

/** @brief A discoverer that sends nothing. */
std::string fake_discoverer(std::string_view, const std::string&) {
  return "PA0FAKE0001";
}

} // namespace

TEST_CASE("logins from the environment take the environment the operator file names, and no demo variable") {
  const std::string key = "fake-key-0000000000";
  const std::string secret = "fake-secret-000000";

  // A KIS_DEMO is not read: the name asked decides.
  auth::EnvLogins values(
    {{"KIS_APP_KEY", key}, {"KIS_APP_SECRET", secret}, {"KIS_CANO", "12345678"}, {"KIS_DEMO", "0"}}
  );
  for (const bool demo : {true, false}) {
    const auto text = document_of(values, demo ? "kis/demo" : "kis/real");
    atl::kis::KisConfig config;
    config.from_json_text(text, "test");
    atl::kis::KisAccount account;
    account.from_json_text(text, "test");
    CHECK(config.is_demo_ == demo);
    CHECK(account.account_number_ == "12345678");
    CHECK(account.product_code_ == "01");
    CHECK(text.find("\"app_key\":\"" + key + "\"") != std::string::npos);
  }
  // An oversized field is no login, never a default (here KIS's product code would become 01).
  values["KIS_ACNT_PRDT_CD"] = std::string(1025, '1');
  CHECK(document_of(values, "kis/real").empty());
  values.erase("KIS_ACNT_PRDT_CD");
  values.erase("KIS_CANO");
  CHECK(auth::EnvStore(values).list().names_.empty());

  values = auth::EnvLogins({{"KIWOOM_APP_KEY", key}, {"KIWOOM_SECRET_KEY", secret}});
  atl::kiwoom::KiwoomConfig kiwoom;
  kiwoom.from_json_text(document_of(values, "kiwoom/real"), "test");
  CHECK(!kiwoom.is_demo_);

  values = auth::EnvLogins({{"TOSS_CLIENT_ID", key}, {"TOSS_CLIENT_SECRET", secret}});
  CHECK(document_of(values, "toss/demo").empty());
  CHECK(auth::EnvStore(values).list().names_ == std::vector<std::string>{"toss/real"});

  values = auth::EnvLogins({{"ALPACA_KEY", key}, {"ALPACA_SECRET", secret}});
  atl::alpaca::AlpacaConfig alpaca;
  alpaca.from_json_text(document_of(values, "alpaca/demo"), "test");
  CHECK(alpaca.key() == key);
  CHECK(alpaca.is_demo_);

  const auth::EnvLogins upbit_keys(
    {{"UPBIT_ACCESS_KEY", key}, {"UPBIT_SECRET_KEY", secret}, {"UPBIT_ACCOUNT_NAME", "main"}}
  );
  CHECK(auth::EnvStore(upbit_keys).list().names_ == std::vector<std::string>{"upbit/real"});
  atl::upbit::UpbitConfig upbit;
  const auto upbit_login = document_of(upbit_keys, "upbit/real");
  CHECK_NOTHROW(upbit.from_json_text(upbit_login, "test"));
  CHECK(upbit_login.find(R"("account_number":"main")") != std::string::npos);
  auth::EnvStore upbit_store(upbit_keys);
  CHECK(auth::status({}, &upbit_store).body_.at("environment_variables").at("upbit").as_array().size() == 3);

  // Binance's two variables hold testnet values: the library's loader refuses a real login, so only demo resolves.
  // The key is Binance's published example, as a file's PEM text.
  const std::string pem =
    "-----BEGIN PRIVATE KEY-----\n"
    "MC4CAQAwBQYDK2VwBCIEIIJEYWtGBrhACmb9Dvy+qa8WEf0lQOl1s4CLIAB9m89u\n"
    "-----END PRIVATE KEY-----\n";
  const auth::EnvLogins binance_keys({{"BINANCE_API_KEY", key}, {"BINANCE_SECRET_KEY", pem}});
  CHECK(auth::EnvStore(binance_keys).list().names_ == std::vector<std::string>{"binance/demo"});
  atl::binance::Config binance;
  CHECK_NOTHROW(binance.from_json_text(document_of(binance_keys, "binance/demo"), "test"));
  CHECK(document_of(binance_keys, "binance/real").empty());

  // auth status shows no character of a value.
  auth::EnvStore shown(values);
  const auto status = auth::status({}, &shown);
  const auto& row = status.body_.at("logins").as_array().at(0).as_object();
  CHECK(row.at("key").as_string() == "****");
  CHECK(status.body_.at("store").as_string() == "environment");

  // A command on that account asks the broker for the number (here a stand-in), as auth login does.
  cmdatl::OperatorConfig config;
  config.broker_ = "alpaca";
  config.env_ = "demo";
  auth::EnvStore store(values);
  std::vector<std::string> documents;
  auth::environment_registration() = auth::EnvRegistration{{}, fake_discoverer};
  CHECK(!cmdatl::runs::read_run_logins(config, auth::lookup_broker("alpaca", ""), &store, documents));
  auth::environment_registration().reset();
  REQUIRE(documents.size() == 1);
  CHECK(documents[0].find("\"account_number\":\"PA0FAKE0001\"") != std::string::npos);

  // A KIS demo account also needs the real login, which one set of keys cannot be: refused.
  values = auth::EnvLogins({{"KIS_APP_KEY", key}, {"KIS_APP_SECRET", secret}, {"KIS_CANO", "12345678"}});
  auth::EnvStore kis(values);
  config.broker_ = "kis";
  const auto refused = cmdatl::runs::read_run_logins(config, auth::lookup_broker("kis", ""), &kis, documents);
  REQUIRE(refused);
  CHECK(refused->body_.at("error").as_object().at("code").as_string() == "auth.not_found");
}

TEST_CASE("the variables are gone from the environment, and from every child, once taken") {
  std::map<std::string, std::string> values;
  for (const auto& broker : auth::brokers()) {
    for (const auto& name : broker.env_vars_) {
      values[name] = "fake-value";
    }
    if (!broker.name_variable_.empty()) {
      values[broker.name_variable_] = "fake-value";
    }
  }
  set_variables(values);
  ::setenv("CMDATL_TEST_CANARY", "present", 1);
  CHECK(auth::take_env_logins().size() == values.size());
  const auto child = cmdatl::run_child({"/usr/bin/env"}, [](const std::string&) {});
  REQUIRE(child.kind_ == cmdatl::ChildResult::Kind::FINISHED);
  // Reduced to names before any assertion, so a failure never prints the environment.
  std::vector<std::string> leaked;
  bool canary = false;
  std::istringstream lines(child.stdout_);
  for (std::string line; std::getline(lines, line);) {
    const auto name = line.substr(0, line.find('='));
    canary = canary || name == "CMDATL_TEST_CANARY";
    if (values.count(name) != 0) {
      leaked.push_back(name);
    }
  }
  for (const auto& [name, value] : values) {
    if (std::getenv(name.c_str()) != nullptr) {
      leaked.push_back(name);
    }
  }
  CHECK(canary);
  CHECK(leaked.empty());
  ::unsetenv("CMDATL_TEST_CANARY");
}
