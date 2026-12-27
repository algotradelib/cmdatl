// Logins from environment variables. Its own executable: it changes the environment. Every value is fake; nothing
// reaches a broker.

#include "./broker-folders.hpp"
#include "./support.hpp"

#include <cmdatl/account/builtin.hpp>
#include <cmdatl/auth/login.hpp>
#include <cmdatl/strategy/runs.hpp>

#include <algotradelib/kis>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace atl = algotradelib;
namespace auth = cmdatl::auth;

const std::string KEY = "fake-key-0000000000";
const std::string SECRET = "fake-secret-000000";

/** @brief Takes the logins of these variables, every other one unset. */
auth::EnvLogins taken_from(const std::map<std::string, std::string>& values) {
  const support::ClearedLogins cleared;
  for (const auto& [name, value] : values) {
    ::setenv(name.c_str(), value.c_str(), 1);
  }
  return auth::take_env_logins();
}

/** @brief A store with one login, or one answer to everything. */
class OneLogin : public auth::CredentialStore {
public:
  OneLogin(auth::StoreStatus status, std::string name, std::string value)
  : status_(status), name_(std::move(name)), value_(std::move(value)) {}

  std::string kind() const override {
    return "memory";
  }

  auth::StoreList list() override {
    auth::StoreList out;
    out.status_ = status_;
    if (status_ == auth::StoreStatus::OK && !name_.empty()) {
      out.names_ = {name_};
    }
    return out;
  }

  auth::StoreAnswer get(const std::string& name) override {
    if (status_ != auth::StoreStatus::OK) {
      return {status_, {}, "test"};
    }
    return name == name_ ?
      auth::StoreAnswer{auth::StoreStatus::OK, value_, {}} :
      auth::StoreAnswer{auth::StoreStatus::NOT_FOUND, {}, {}};
  }

  auth::StoreAnswer put(const std::string&, const std::string&) override {
    return {};
  }

  auth::StoreAnswer remove(const std::string&) override {
    return {};
  }

private:
  auth::StoreStatus status_;
  std::string name_;
  std::string value_;
};

/** @brief A store of this status and login with the variables' logins behind it. */
auth::LoginStore store_of(
  const auth::EnvLogins& variables, auth::StoreStatus status = auth::StoreStatus::OK, const std::string& name = "",
  const std::string& value = ""
) {
  return auth::LoginStore(std::make_unique<OneLogin>(status, name, value), variables);
}

/** @brief An operator's file naming a broker's account. */
cmdatl::OperatorConfig account_of(const std::string& broker, const std::string& env) {
  cmdatl::OperatorConfig config;
  config.broker_ = broker;
  config.env_ = env;
  return config;
}

/** @brief A refusal's code and hint. */
std::pair<std::string, std::string> refusal_of(const std::optional<cmdatl::Reply>& reply) {
  REQUIRE(reply);
  const auto& error = reply->body_.at("error").as_object();
  return {std::string(error.at("code").as_string()), std::string(error.at("next").as_string())};
}

} // namespace

TEST_CASE("the variables make each broker's demo and real logins and are gone once taken") {
  // Binance's published example key, as a file's PEM text.
  const std::string pem =
    "-----BEGIN PRIVATE KEY-----\n"
    "MC4CAQAwBQYDK2VwBCIEIIJEYWtGBrhACmb9Dvy+qa8WEf0lQOl1s4CLIAB9m89u\n"
    "-----END PRIVATE KEY-----\n";
  const std::map<std::string, std::string> values{
    {"KIS_DEMO_API_KEY", KEY}, {"KIS_DEMO_SECRET_KEY", SECRET}, {"KIS_DEMO_ACCOUNT_NUMBER", "12345678"},
    {"KIS_API_KEY", KEY}, {"KIS_SECRET_KEY", SECRET}, {"KIWOOM_API_KEY", KEY}, {"TOSS_API_KEY", KEY},
    {"TOSS_SECRET_KEY", SECRET}, {"ALPACA_DEMO_API_KEY", KEY}, {"ALPACA_DEMO_SECRET_KEY", SECRET},
    {"UPBIT_API_KEY", KEY}, {"UPBIT_SECRET_KEY", SECRET}, {"BINANCE_API_KEY", KEY}, {"BINANCE_SECRET_KEY", pem},
    {"BINANCE_DEMO_API_KEY", KEY}, {"BINANCE_DEMO_SECRET_KEY", pem}
  };
  const auto taken = taken_from(values);
  std::vector<std::string> names;
  for (const auto& login : taken.logins_) {
    names.push_back(login.first);
  }
  // Kiwoom's is incomplete, and Binance's config takes no real login.
  CHECK(
    names == std::vector<std::string>{"alpaca/demo", "binance/demo", "kis/demo", "kis/real", "toss/real", "upbit/real"}
  );
  CHECK(taken.names_.size() == values.size());
  for (const auto& [name, value] : values) {
    CHECK(std::getenv(name.c_str()) == nullptr);
  }

  // auth status shows no character of a value, also where the system has no store, and every variable set.
  auth::env_logins() = taken;
  auto none = store_of(taken, auth::StoreStatus::NONE);
  const auto status = auth::status({std::string("kis"), std::nullopt}, &none);
  auth::env_logins() = {};
  CHECK(status.body_.at("store").is_null());
  const auto& rows = status.body_.at("logins").as_array();
  REQUIRE(rows.size() == 2);
  CHECK(rows[0].at("key").as_string() == "****");
  CHECK(rows[0].at("account").as_string() == "****");
  CHECK(rows[0].at("store").as_string() == "environment");
  CHECK(status.body_.at("environment_variables").at("binance").as_array().size() == 4);
  CHECK(status.body_.at("environment_variables").at("kiwoom").as_array().size() == 1);
}

TEST_CASE("a stored login comes before the variables and a locked store stops") {
  const auto taken = taken_from({{"TOSS_API_KEY", KEY}, {"TOSS_SECRET_KEY", SECRET}});
  auto stored = store_of(taken, auth::StoreStatus::OK, "toss/real", "stored");
  CHECK(stored.get("toss/real").value_ == "stored");
  CHECK(!stored.get("toss/real").from_variables_);
  CHECK(stored.list().from_variables_.empty());
  for (const auto status : {auth::StoreStatus::OK, auth::StoreStatus::NONE}) {
    auto absent = store_of(taken, status);
    CHECK(absent.get("toss/real").from_variables_);
    CHECK(absent.list().from_variables_ == std::vector<std::string>{"toss/real"});
  }
  for (const auto status : {auth::StoreStatus::LOCKED, auth::StoreStatus::UNAVAILABLE}) {
    auto failing = store_of(taken, status);
    CHECK(failing.get("toss/real").status_ == status);
    CHECK(failing.get("toss/real").value_.empty());
    CHECK(failing.list().from_variables_.empty());
  }
}

TEST_CASE("a KIS demo account runs from variables without the real account number and a real one needs it") {
  const auto taken = taken_from(
    {{"KIS_DEMO_API_KEY", KEY}, {"KIS_DEMO_SECRET_KEY", SECRET}, {"KIS_DEMO_ACCOUNT_NUMBER", "12345678"},
      {"KIS_API_KEY", KEY}, {"KIS_SECRET_KEY", SECRET}}
  );
  auto store = store_of(taken);
  const auto broker = auth::lookup_broker("kis", "");
  const auto read = [](const cmdatl::OperatorConfig& config, const std::vector<std::string>& documents) {
    atl::kis::KisConfig trading;
    atl::kis::KisAccount account;
    std::optional<atl::kis::KisConfig> market;
    auto effective = config;
    return cmdatl::read_builtin_logins<atl::kis::KisBlockingClient>(
      config, documents, trading, account, market, effective
    );
  };
  std::vector<std::string> documents;
  const auto demo = account_of("kis", "demo");
  REQUIRE(!cmdatl::runs::read_run_logins(demo, broker, &store, documents));
  CHECK(!read(demo, documents));
  const auto real = account_of("kis", "real");
  REQUIRE(!cmdatl::runs::read_run_logins(real, broker, &store, documents));
  const auto refused = read(real, documents);
  REQUIRE(refused);
  CHECK(refused->find("KIS_ACCOUNT_NUMBER") != std::string::npos);

  // A missing login's hint names the variables; the market data's leaves out the account number.
  auto empty = store_of({});
  auto [code, next] = refusal_of(cmdatl::runs::read_run_logins(demo, broker, &empty, documents));
  CHECK(code == "auth.not_found");
  CHECK(next.find("KIS_DEMO_API_KEY, KIS_DEMO_SECRET_KEY, KIS_DEMO_ACCOUNT_NUMBER before") != std::string::npos);
  auto market = store_of({}, auth::StoreStatus::OK, "kis/demo", taken.logins_.at("kis/demo"));
  std::tie(code, next) = refusal_of(cmdatl::runs::read_run_logins(demo, broker, &market, documents));
  CHECK(next.find("KIS_API_KEY, KIS_SECRET_KEY before") != std::string::npos);
}

TEST_CASE("a broker folder's variables answer where no login is stored and are gone once taken") {
  const support::BrokerFolders project;
  const auto folder = project.folder(
    "acme",
    "display = \"A broker\"\ndemo = true\nvariables = \"ACME\"\n"
    "[[fields]]\nname = \"appKey\"\nprompt = \"App key: \"\nvariable = \"API_KEY\"\n"
    "[[fields]]\nname = \"region\"\nprompt = \"Region: \"\ndefault = \"kr\"\nvariable = \"REGION\"\n"
  );
  const auto broker = auth::lookup_broker("acme", folder.string());
  REQUIRE(broker.folder_);
  const std::vector<std::string> names{"ACME_API_KEY", "ACME_REGION", "ACME_DEMO_API_KEY", "ACME_DEMO_REGION"};
  for (const auto& name : names) {
    ::unsetenv(name.c_str());
  }
  ::setenv("ACME_API_KEY", KEY.c_str(), 1);
  ::setenv("ACME_DEMO_API_KEY", "fake-demo-key", 1);
  ::setenv("ACME_DEMO_REGION", "us", 1);
  auth::take_folder_logins(*broker.folder_);
  const auto taken = std::exchange(auth::env_logins(), {});
  for (const auto& name : names) {
    CHECK(std::getenv(name.c_str()) == nullptr);
  }

  // As a stored login reaches the adapter: the default written in, and demo.
  std::vector<std::string> documents;
  auto none = store_of(taken, auth::StoreStatus::NONE);
  REQUIRE(!cmdatl::runs::read_run_logins(account_of("acme", "real"), broker, &none, documents));
  CHECK(documents.at(0) == R"({"appKey":")" + KEY + R"(","region":"kr","demo":false})");
  REQUIRE(!cmdatl::runs::read_run_logins(account_of("acme", "demo"), broker, &none, documents));
  CHECK(documents.at(0) == R"({"appKey":"fake-demo-key","region":"us","demo":true})");
  auto stored = store_of(
    taken, auth::StoreStatus::OK, "acme/real", auth::folder_login_text(folder.string(), {{"appKey", "stored"}})
  );
  REQUIRE(!cmdatl::runs::read_run_logins(account_of("acme", "real"), broker, &stored, documents));
  CHECK(documents.at(0) == R"({"appKey":"stored"})");

  auto empty = store_of({}, auth::StoreStatus::NONE);
  const auto [code, next] =
    refusal_of(cmdatl::runs::read_run_logins(account_of("acme", "demo"), broker, &empty, documents));
  CHECK(code == "auth.no_store");
  CHECK(next == "the operator sets ACME_DEMO_API_KEY before cmdatl starts");
}

TEST_CASE("the account number of a login from variables is asked of the broker and a stored one's is not") {
  auto taken = taken_from({{"ALPACA_DEMO_API_KEY", KEY}, {"ALPACA_DEMO_SECRET_KEY", SECRET}});
  auth::env_logins().discover_ = [](std::string_view, const std::string&) {
    return std::string("PA0FAKE0001");
  };
  const auto config = account_of("alpaca", "demo");
  const auto broker = auth::lookup_broker("alpaca", "");
  std::vector<std::string> documents;
  auto variables = store_of(taken);
  CHECK(!cmdatl::runs::read_run_logins(config, broker, &variables, documents));
  REQUIRE(documents.size() == 1);
  CHECK(documents[0].find("\"account_number\":\"PA0FAKE0001\"") != std::string::npos);
  auto stored = store_of(taken, auth::StoreStatus::OK, "alpaca/demo", "{}");
  CHECK(!cmdatl::runs::read_run_logins(config, broker, &stored, documents));
  CHECK(documents[0] == "{}");
  auth::env_logins() = {};
}
