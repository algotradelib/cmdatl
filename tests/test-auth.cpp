#include <cmdatl/auth/login.hpp>
#include <cmdatl/brokers/derive.hpp>
#include <cmdatl/strategy/spec.hpp>

#include <catch2/catch_test_macros.hpp>

#include "paper-support.hpp"
#include "support.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#endif

using namespace support;

namespace {

namespace auth = cmdatl::auth;
namespace json = boost::json;
using cmdatl::Exit;
using cmdatl::Reply;

/** @brief A store in memory, whose answers a test can turn into locked or unavailable ones. */
class MemoryStore : public auth::CredentialStore {
public:
  /** @brief The logins. */
  std::map<std::string, std::string> items_;
  /** @brief An answer every call gives instead of doing its work, unless `OK`. */
  auth::StoreStatus fail_{auth::StoreStatus::OK};
  /** @brief An answer only `put` gives, unless `OK`. */
  auth::StoreStatus fail_put_{auth::StoreStatus::OK};
  /** @brief An answer only `get` gives, unless `OK`. */
  auth::StoreStatus fail_get_{auth::StoreStatus::OK};
  /** @brief An answer only `remove` gives, unless `OK`. */
  auth::StoreStatus fail_remove_{auth::StoreStatus::OK};
  /** @brief How many times `put` was called. */
  int puts_{0};

  std::string kind() const override {
    return "memory";
  }

  auth::StoreList list() override {
    auth::StoreList result;
    result.status_ = fail_;
    if (fail_ != auth::StoreStatus::OK) {
      result.detail_ = "test";
      return result;
    }
    for (const auto& item : items_) {
      result.names_.push_back(item.first);
    }
    return result;
  }

  auth::StoreAnswer get(const std::string& name) override {
    if (fail_ != auth::StoreStatus::OK || fail_get_ != auth::StoreStatus::OK) {
      return {fail_ != auth::StoreStatus::OK ? fail_ : fail_get_, {}, "test"};
    }
    const auto found = items_.find(name);
    if (found == items_.end()) {
      return {auth::StoreStatus::NOT_FOUND, {}, {}};
    }
    return {auth::StoreStatus::OK, found->second, {}};
  }

  auth::StoreAnswer put(const std::string& name, const std::string& value) override {
    ++puts_;
    if (fail_ != auth::StoreStatus::OK || fail_put_ != auth::StoreStatus::OK) {
      return {fail_ != auth::StoreStatus::OK ? fail_ : fail_put_, {}, "test"};
    }
    items_[name] = value;
    return {auth::StoreStatus::OK, {}, {}};
  }

  auth::StoreAnswer remove(const std::string& name) override {
    if (fail_ != auth::StoreStatus::OK || fail_remove_ != auth::StoreStatus::OK) {
      return {fail_ != auth::StoreStatus::OK ? fail_ : fail_remove_, {}, "test"};
    }
    return {items_.erase(name) > 0 ? auth::StoreStatus::OK : auth::StoreStatus::NOT_FOUND, {}, {}};
  }

  std::optional<Reply> change_refusal() const override {
    return fail_ == auth::StoreStatus::NONE ? std::optional<Reply>(auth::no_store_reply()) : std::nullopt;
  }
};

/**
 * @brief A store in files, one per login, so a forked child's login can be read back by the parent.
 */
class FileStore : public auth::CredentialStore {
public:
  /**
   * @brief A store in a directory.
   * @param dir The directory.
   */
  explicit FileStore(std::filesystem::path dir) : dir_(std::move(dir)) {}

  std::string kind() const override {
    return "files";
  }

  auth::StoreList list() override {
    auth::StoreList result;
    result.status_ = auth::StoreStatus::OK;
    for (const auto& entry : std::filesystem::directory_iterator(dir_)) {
      auto name = entry.path().filename().string();
      std::replace(name.begin(), name.end(), '_', '/');
      result.names_.push_back(name);
    }
    std::sort(result.names_.begin(), result.names_.end());
    return result;
  }

  auth::StoreAnswer get(const std::string& name) override {
    const auto path = file(name);
    if (!std::filesystem::exists(path)) {
      return {auth::StoreStatus::NOT_FOUND, {}, {}};
    }
    return {auth::StoreStatus::OK, slurp(path), {}};
  }

  auth::StoreAnswer put(const std::string& name, const std::string& value) override {
    spit(file(name), value);
    return {auth::StoreStatus::OK, {}, {}};
  }

  auth::StoreAnswer remove(const std::string& name) override {
    return {std::filesystem::remove(file(name)) ? auth::StoreStatus::OK : auth::StoreStatus::NOT_FOUND, {}, {}};
  }

private:
  std::filesystem::path dir_;

  std::filesystem::path file(std::string name) const {
    std::replace(name.begin(), name.end(), '/', '_');
    return dir_ / name;
  }
};

/** @brief A pipe whose read end holds a text and then ends, as standard input that is not a terminal. */
class Input {
public:
  /**
   * @brief Writes the text into a new pipe and closes its write end.
   * @param text The text.
   */
  explicit Input(const std::string& text = "") {
    int ends[2] = {-1, -1};
    REQUIRE(::pipe(ends) == 0);
    REQUIRE(::write(ends[1], text.data(), text.size()) == static_cast<ssize_t>(text.size()));
    ::close(ends[1]);
    fd_ = ends[0];
  }

  Input(const Input&) = delete;
  Input& operator=(const Input&) = delete;

  /** @brief Closes the read end. */
  ~Input() {
    ::close(fd_);
  }

  /**
   * @brief The read end.
   * @return The descriptor.
   */
  int fd() const noexcept {
    return fd_;
  }

private:
  int fd_{-1};
};

const std::string KEY = "KEY-0123456789";
const std::string SECRET = "SECRET-9876543210";
const std::string HTS_ID = "HTSID-24680";

/** @brief Every reply and prompt text a test saw, for the secret sweep. */
std::vector<std::string>& seen() {
  static std::vector<std::string> texts;
  return texts;
}

/**
 * @brief Runs `auth login` with flags and a document on standard input (not a terminal).
 * @param store The store.
 * @param broker `--broker`.
 * @param env `--env`, or empty for none.
 * @param document The document.
 * @param force `--force`.
 * @param account_name `--account-name`, if given.
 * @return The reply.
 */
Reply login_with(
  MemoryStore& store, const std::string& broker, const std::string& env, const std::string& document,
  bool force = false, std::optional<std::string> account_name = std::nullopt
) {
  auth::LoginRequest request;
  request.broker_ = broker;
  if (!env.empty()) {
    request.env_ = env;
  }
  request.with_secret_ = true;
  request.force_ = force;
  request.account_name_ = std::move(account_name);
  // A broker that lists its accounts names one; nothing is sent.
  request.discover_ = [](const std::string&) {
    return std::string("PA0000000001");
  };
  const Input in(document);
  std::ostringstream prompts;
  auto reply = auth::login(request, in.fd(), prompts, &store);
  seen().push_back(json::serialize(reply.body_));
  seen().push_back(prompts.str());
  return reply;
}

std::string code(const Reply& reply) {
  const auto* error = reply.body_.if_contains("error");
  return error == nullptr ? "" : std::string(error->as_object().at("code").as_string());
}

std::string kis_document(const std::string& extra = "") {
  return R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"12345678")" + extra + "}";
}

/** @brief A client a library might list that has no row of cmdatl's facts: it has only a traits name. */
struct UnrowedClient {};

} // namespace

namespace algotradelib {

/** @brief The unrowed client's traits: its name, all that cmdatl reads of a client without a row. */
template <>
struct BrokerTraits<UnrowedClient> {
  /** @brief The name, which no row of `builtin::FACTS` has. */
  static constexpr std::string_view name = "unrowed";
};

} // namespace algotradelib

TEST_CASE("a listed client without a facts row is not offered") {
  using Listed = algotradelib::type_list<UnrowedClient>;
  static_assert(!cmdatl::brokers::has_facts<UnrowedClient>);
  static_assert(!cmdatl::brokers::lists_every_row<Listed>(), "a row naming no listed client fails the rule");
  CHECK(cmdatl::brokers::catalog_of<Listed>().empty());
  CHECK(cmdatl::builtin::from_word("unrowed") == nullptr);
}

TEST_CASE("the built-in catalog reads the library's traits and auth lists the brokers by the user's word") {
  const auto& catalog = cmdatl::brokers::catalog();
  const auto& listed = cmdatl::auth::brokers();
  const std::vector<std::string> words{"kis", "kiwoom", "toss", "alpaca", "upbit", "binance"};
  const std::vector<bool> demo{true, true, false, true, false, true};
  REQUIRE(catalog.size() == 6);
  REQUIRE(listed.size() == 6);
  // The intervals each serves.
  const std::vector<std::vector<std::string>> intervals{
    {"1m", "1d", "1w", "1mo", "1y"}, {"1m", "1d", "1w", "1mo", "1y"}, {"1m", "1d"},
    {"1m", "5m", "15m", "30m", "1h", "1d"}, {"1s", "1m", "3m", "5m", "10m", "15m", "30m", "1h", "4h", "1d"},
    {"1s", "1m", "3m", "5m", "15m", "30m", "1h", "2h", "4h", "6h", "8h", "12h", "1d", "3d", "1w", "1mo"}
  };
  for (std::size_t i = 0; i < 6; ++i) {
    CHECK(catalog[i].intervals_ == intervals[i]);
    CHECK(catalog[i].facts_ == &cmdatl::builtin::FACTS[i]);
    CHECK(catalog[i].has_demo_ == demo[i]);
    CHECK(listed[i].name_ == words[i]);
    CHECK(listed[i].has_demo_ == demo[i]);
  }
}

TEST_CASE("auth login stores each broker's canonical document, masked in the reply") {
  MemoryStore store;
  auto reply = login_with(store, "kis", "demo", kis_document());
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(
    store.items_.at("kis/demo") ==
    R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"12345678","demo":true})"
  );
  CHECK(reply.body_.at("broker").as_string() == "kis");
  CHECK(reply.body_.at("environment").as_string() == "demo");
  CHECK(reply.body_.at("key").as_string() == "KE****");
  CHECK(reply.body_.at("account").as_string() == "12****");
  CHECK(reply.body_.at("checked").as_bool() == false);
  CHECK(reply.body_.at("replaced").as_bool() == false);

  reply = login_with(store, "kis", "real", kis_document(R"(,"account_product_code":"22","demo":false)"));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.at("kis/real").find(R"("account_product_code":"22","demo":false)") != std::string::npos);

  reply = login_with(store, "kiwoom", "demo", R"({"appkey":")" + KEY + R"(","secretkey":")" + SECRET + R"("})");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(
    store.items_.at("kiwoom/demo") ==
    R"({"appkey":")" + KEY + R"(","secretkey":")" + SECRET + R"(","demo":true,"account_number":"PA0000000001"})"
  );
  CHECK(reply.body_.at("account").as_string() == "PA****");

  // Toss has no demo: no --env needed, real only, and no demo field stored.
  reply = login_with(store, "toss", "", R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"("})");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("environment").as_string() == "real");
  CHECK(
    store.items_.at("toss/real") ==
    R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"(","account_number":"PA0000000001"})"
  );

  // Upbit names no account number: its word is stored as it, or the operator's name, and shown whole.
  const std::string upbit = R"({"access_key":")" + KEY + R"(","secret_key":")" + SECRET + R"("})";
  CHECK(code(login_with(store, "upbit", "", upbit, false, std::string("a/b"))) == "usage.bad_value");
  CHECK(code(login_with(store, "upbit", "", upbit, false, std::string("Main"))) == "usage.bad_value");
  CHECK(code(login_with(store, "toss", "", upbit, true, std::string("main"))) == "usage.bad_value");
  CHECK(store.items_.count("upbit/real") == 0);
  reply = login_with(store, "upbit", "", upbit);
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("account").as_string() == "upbit");
  reply = login_with(store, "upbit", "", upbit, true, std::string("main"));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.at("upbit/real") == upbit.substr(0, upbit.size() - 1) + R"(,"account_number":"main"})");
  CHECK(reply.body_.at("account").as_string() == "main");
}

TEST_CASE("auth login refuses a document that is not the broker's, and stores nothing") {
  const std::vector<std::pair<std::string, std::string>> refused{
    {"kis", kis_document(R"(,"access_token":"t")")},
    {"kis", kis_document(R"(,"demo":"true")")},
    {"kis", kis_document(R"(,"demo":false)")},
    {"kis", R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"("})"},
    {"kis", R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"1234"})"},
    {"kis", kis_document(R"(,"account_product_code":"7")")},
    {"kis", R"({"app_key":")" + KEY + R"(","app_secret":7,"account_number":"12345678"})"},
    {"kis", R"({"app_key":"","app_secret":")" + SECRET + R"(","account_number":"12345678"})"},
    {"kiwoom", R"({"appkey":")" + KEY + R"(","secretkey":")" + SECRET + R"(","account_number":"12345678"})"},
    {"toss", R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"(","demo":false})"},
    {"toss", R"({")" + SECRET + R"(":1,"client_id":")" + KEY + R"(","client_secret":"x"})"},
    {"kis", "not json " + SECRET},
    {"kis", R"([")" + SECRET + R"("])"},
  };
  for (const auto& [broker, document] : refused) {
    INFO(broker << " " << document);
    MemoryStore store;
    const auto reply = login_with(store, broker, broker == "toss" ? "" : "demo", document);
    CHECK(reply.exit_ == Exit::FAILED);
    CHECK(code(reply) == "auth.bad_document");
    CHECK(store.puts_ == 0);
  }
}

TEST_CASE("auth login without a terminal never asks: each missing value is a usage error") {
  MemoryStore store;
  std::ostringstream prompts;
  const Input in;
  auth::LoginRequest request;
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.missing_argument");
  request.broker_ = "kis";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.missing_argument");
  request.env_ = "demo";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.missing_argument");
  request.env_ = "paper";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.bad_value");
  request.broker_ = "toss";
  request.env_ = "demo";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.bad_value");
  // A name a broker folder can have needs its folder; no broker can have the other.
  request.broker_ = "nobroker";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.missing_argument");
  request.broker_ = "No_Broker";
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.bad_value");
  CHECK(prompts.str().empty());
  CHECK(store.puts_ == 0);
}

TEST_CASE("auth login replaces a stored login only with --force") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "absent").string());
  MemoryStore store;
  REQUIRE(login_with(store, "kis", "demo", kis_document()).exit_ == Exit::OK);
  const auto before = store.items_.at("kis/demo");
  const auto other = kis_document(R"(,"account_product_code":"22")");
  auto reply = login_with(store, "kis", "demo", other);
  CHECK(code(reply) == "auth.exists");
  CHECK(store.items_.at("kis/demo") == before);
  reply = login_with(store, "kis", "demo", other, true);
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("replaced").as_bool());
  CHECK(store.items_.at("kis/demo") != before);
  // Another environment is another login.
  CHECK(login_with(store, "kis", "real", kis_document()).exit_ == Exit::OK);
  CHECK(store.items_.size() == 2);
}

TEST_CASE("auth login answers a locked or failing store, and no store at all") {
  MemoryStore locked;
  locked.fail_ = auth::StoreStatus::LOCKED;
  CHECK(code(login_with(locked, "kis", "demo", kis_document())) == "auth.store_locked");
  MemoryStore failing;
  failing.fail_ = auth::StoreStatus::UNAVAILABLE;
  CHECK(code(login_with(failing, "kis", "demo", kis_document())) == "auth.no_store");
  MemoryStore put_locked;
  put_locked.fail_put_ = auth::StoreStatus::LOCKED;
  CHECK(code(login_with(put_locked, "kis", "demo", kis_document())) == "auth.store_locked");
  CHECK(put_locked.items_.empty());
  // A store that fails while storing cannot say whether it stored: the reply does not claim nothing changed.
  MemoryStore put_failing;
  put_failing.fail_put_ = auth::StoreStatus::UNAVAILABLE;
  const auto uncertain = login_with(put_failing, "kis", "demo", kis_document());
  CHECK(code(uncertain) == "auth.no_store");
  const auto message = std::string(uncertain.body_.at("error").at("message").as_string());
  CHECK(message.find("did not confirm") != std::string::npos);
  CHECK(message.find("nothing changed") == std::string::npos);

  std::ostringstream prompts;
  const Input in(kis_document());
  auth::LoginRequest request;
  request.broker_ = "kis";
  request.env_ = "demo";
  request.with_secret_ = true;
  MemoryStore none;
  none.fail_ = auth::StoreStatus::NONE;
  CHECK(code(auth::login(request, in.fd(), prompts, &none)) == "auth.no_store");
  CHECK(none.puts_ == 0);
}

TEST_CASE("auth login stops on SIGINT, SIGTERM or SIGHUP before storing") {
  MemoryStore store;
  cmdatl::interruption = 1;
  const auto reply = login_with(store, "kis", "demo", kis_document());
  cmdatl::interruption = 0;
  CHECK(reply.exit_ == Exit::INTERRUPTED);
  CHECK(code(reply) == "interrupted");
  CHECK(store.puts_ == 0);
}

TEST_CASE("auth status shows the stored logins masked, and which variables are set") {
  MemoryStore store;
  REQUIRE(login_with(store, "kis", "demo", kis_document()).exit_ == Exit::OK);
  REQUIRE(
    login_with(store, "toss", "", R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"("})").exit_ ==
    Exit::OK
  );
  REQUIRE(
    login_with(store, "kis", "real", kis_document(R"(,"demo":false,"hts_id":")" + HTS_ID + R"(")")).exit_ == Exit::OK
  );
  store.items_["junk"] = "x";
  auto reply = auth::status({}, &store);
  seen().push_back(json::serialize(reply.body_));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("store").as_string() == "memory");
  const auto& logins = reply.body_.at("logins").as_array();
  REQUIRE(logins.size() == 3);
  CHECK(logins[0].at("broker").as_string() == "kis");
  CHECK(logins[0].at("key").as_string() == "KE****");
  CHECK(logins[0].at("account").as_string() == "12****");
  CHECK(logins[0].at("hts_id").is_null());
  CHECK(logins[0].at("checked").as_bool() == false);
  // The HTS ID under its own key, masked; the account beside it is still the account's.
  CHECK(logins[1].at("environment").as_string() == "real");
  CHECK(logins[1].at("hts_id").as_string() == "HT****");
  CHECK(logins[1].at("account").as_string() == "12****");
  CHECK(logins[2].at("broker").as_string() == "toss");
  CHECK(logins[2].at("environment").as_string() == "real");
  CHECK(logins[2].at("account").as_string() == "PA****");
  CHECK(reply.body_.at("environment_variables").as_object().contains("kiwoom"));

  const auth::LoginFilter only_toss{std::string("toss"), std::nullopt};
  CHECK(auth::status(only_toss, &store).body_.at("logins").as_array().size() == 1);

  CHECK(code(auth::status({std::string("No_Broker"), std::nullopt}, &store)) == "usage.bad_value");
  // A name a broker folder can have is a filter whether or not the folder is installed: no login matches it here.
  CHECK(auth::status({std::string("nobroker"), std::nullopt}, &store).body_.at("logins").as_array().empty());
  CHECK(code(auth::status({std::nullopt, std::string("paper")}, &store)) == "usage.bad_value");

  store.fail_get_ = auth::StoreStatus::LOCKED;
  reply = auth::status({}, &store);
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("logins").as_array()[0].at("locked").as_bool());
  CHECK_FALSE(reply.body_.at("logins").as_array()[0].as_object().contains("key"));
  store.fail_get_ = auth::StoreStatus::UNAVAILABLE;
  CHECK(code(auth::status({}, &store)) == "auth.no_store");
  store.fail_get_ = auth::StoreStatus::OK;

  store.fail_ = auth::StoreStatus::LOCKED;
  CHECK(code(auth::status({}, &store)) == "auth.store_locked");
  store.fail_ = auth::StoreStatus::NONE;
  reply = auth::status({}, &store);
  CHECK(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("store").is_null());
  CHECK(reply.body_.at("logins").as_array().empty());
}

TEST_CASE("auth logout removes one login, and asks which only on a terminal") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "absent").string());
  MemoryStore store;
  REQUIRE(login_with(store, "kis", "demo", kis_document()).exit_ == Exit::OK);
  REQUIRE(login_with(store, "kis", "real", kis_document()).exit_ == Exit::OK);
  std::ostringstream prompts;
  const Input in;
  CHECK(code(auth::logout({std::string("kis"), std::nullopt}, in.fd(), prompts, &store)) == "usage.missing_argument");
  const auto reply = auth::logout({std::string("kis"), std::string("demo")}, in.fd(), prompts, &store);
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(reply.body_.at("removed").as_string() == "kis/demo");
  CHECK(store.items_.count("kis/demo") == 0);
  CHECK(code(auth::logout({std::string("kiwoom"), std::nullopt}, in.fd(), prompts, &store)) == "auth.not_found");
  MemoryStore none;
  none.fail_ = auth::StoreStatus::NONE;
  CHECK(code(auth::logout({}, in.fd(), prompts, &none)) == "auth.no_store");
  CHECK(code(auth::logout({std::string("kis"), std::string("x")}, in.fd(), prompts, &store)) == "usage.bad_value");
  CHECK(prompts.str().empty());
}

TEST_CASE("a login under a store partition's name reserved later is listed and removed and none is made") {
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "absent").string());
  MemoryStore store;
  store.items_["kis-krx/real"] = "{}";
  const auto listed = auth::status({std::string("kis-krx"), std::nullopt}, &store).body_.at("logins").as_array();
  REQUIRE(listed.size() == 1);
  CHECK(listed[0].at("broker").as_string() == "kis-krx");
  CHECK(code(auth::status({std::string("mock"), std::nullopt}, &store)) == "usage.bad_value");
  std::ostringstream prompts;
  const Input in;
  CHECK(auth::logout({std::string("kis-krx"), std::string("real")}, in.fd(), prompts, &store).exit_ == Exit::OK);
  CHECK(store.items_.count("kis-krx/real") == 0);
  auth::LoginRequest request;
  request.broker_ = "kis-krx";
  request.adapter_ = dir.path().string();
  CHECK(code(auth::login(request, in.fd(), prompts, &store)) == "usage.bad_value");
}

TEST_CASE("auth logout and a replacing login remove the old login's saved token as far as they can") {
  namespace network = algotradelib::network;
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "cache").string());
  const auto folder = dir.path() / "cache" / "cmdatl" / "tokens";
  std::filesystem::create_directories(folder);
  std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
  network::FileTokenStore tokens(folder.string());
  const auto publish = [&tokens](const std::string& identity) {
    const auto held = tokens.lock(identity);
    REQUIRE(held);
    REQUIRE(
      !tokens.publish(identity, {"fake-token-" + identity, std::chrono::system_clock::now() + std::chrono::hours(1)})
    );
  };
  const auto saved = [&tokens](const std::string& identity) {
    const auto loaded = tokens.load(identity);
    REQUIRE(loaded);
    return loaded.value().has_value();
  };
  const auto warning = [](const Reply& reply) {
    const auto* found = reply.body_.if_contains("token_warning");
    return found == nullptr ? std::string() : std::string(found->as_string());
  };
  const std::string other_key = "KEY-OTHER-55555";
  const auto kis_demo = network::token_identity("kis", "demo", KEY);
  const auto kis_real = network::token_identity("kis", "real", KEY);
  const auto kis_real_other = network::token_identity("kis", "real", other_key);
  const auto kiwoom_demo = network::token_identity("kiwoom", "demo", KEY);
  const auto kiwoom = R"({"appkey":")" + KEY + R"(","secretkey":")" + SECRET + R"("})";
  std::vector<std::string> replies;
  std::ostringstream prompts;
  const Input in;
  const auto logout = [&](MemoryStore& store, const std::string& broker, const std::string& env) {
    auto reply = auth::logout({broker, env}, in.fd(), prompts, &store);
    replies.push_back(json::serialize(reply.body_));
    return reply;
  };

  MemoryStore store;
  REQUIRE(login_with(store, "kis", "demo", kis_document()).exit_ == Exit::OK);
  REQUIRE(login_with(store, "kis", "real", kis_document()).exit_ == Exit::OK);
  REQUIRE(login_with(store, "kiwoom", "demo", kiwoom).exit_ == Exit::OK);
  for (const auto& identity : {kis_demo, kis_real, kis_real_other, kiwoom_demo}) {
    publish(identity);
  }

  // Logout: the demo login's token goes, the real login's (same key, other environment) stays.
  auto reply = logout(store, "kis", "demo");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(warning(reply).empty());
  CHECK(!saved(kis_demo));
  CHECK(saved(kis_real));
  CHECK(saved(kiwoom_demo));

  // A replacing login: the old key's token goes, the new key's stays.
  const auto other_real =
    R"({"app_key":")" + other_key + R"(","app_secret":")" + SECRET + R"(","account_number":"12345678","demo":false})";
  reply = login_with(store, "kis", "real", other_real, true);
  replies.push_back(json::serialize(reply.body_));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(warning(reply).empty());
  CHECK(!saved(kis_real));
  CHECK(saved(kis_real_other));

  // A folder that is not private: the login goes all the same, and the reply says the token may remain and how to fix.
  std::filesystem::permissions(folder, std::filesystem::perms::owner_all | std::filesystem::perms::others_read);
  reply = logout(store, "kiwoom", "demo");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.count("kiwoom/demo") == 0);
  CHECK(
    warning(reply).find("may still be usable until it expires (token store: the folder is not private") !=
    std::string::npos
  );
  CHECK(warning(reply).find(folder.string()) != std::string::npos);
  CHECK(warning(reply).find("chmod 700") != std::string::npos);
  reply = login_with(store, "kis", "real", kis_document(R"(,"demo":false)"), true);
  replies.push_back(json::serialize(reply.body_));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.at("kis/real").find(other_key) == std::string::npos);
  CHECK(warning(reply).find("chmod 700") != std::string::npos);
  std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
  CHECK(saved(kiwoom_demo));
  CHECK(saved(kis_real_other));

  // A token file that cannot be removed for another reason: the login goes, the warning names no chmod.
  {
    const auto held = tokens.lock(kiwoom_demo);
    REQUIRE(held);
    REQUIRE(!tokens.remove(kiwoom_demo));
  }
  std::filesystem::create_directories(folder / (kiwoom_demo + ".token") / "kept");
  REQUIRE(login_with(store, "kiwoom", "demo", kiwoom).exit_ == Exit::OK);
  reply = logout(store, "kiwoom", "demo");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(warning(reply).find("could not be removed") != std::string::npos);
  CHECK(warning(reply).find("chmod") == std::string::npos);
  std::filesystem::remove_all(folder / (kiwoom_demo + ".token"));

  // The store will not give the login back but deletes it: the login goes, and the token may remain.
  publish(kiwoom_demo);
  REQUIRE(login_with(store, "kiwoom", "demo", kiwoom).exit_ == Exit::OK);
  store.fail_get_ = auth::StoreStatus::LOCKED;
  reply = logout(store, "kiwoom", "demo");
  store.fail_get_ = auth::StoreStatus::OK;
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.count("kiwoom/demo") == 0);
  CHECK(warning(reply).find("the stored login could not be read") != std::string::npos);
  CHECK(saved(kiwoom_demo));

  // A delete that fails answers as it always did.
  REQUIRE(login_with(store, "kiwoom", "demo", kiwoom).exit_ == Exit::OK);
  store.fail_remove_ = auth::StoreStatus::UNAVAILABLE;
  reply = logout(store, "kiwoom", "demo");
  store.fail_remove_ = auth::StoreStatus::OK;
  CHECK(reply.exit_ == Exit::FAILED);
  CHECK(code(reply) == "auth.no_store");
  CHECK(!reply.body_.contains("token_warning"));
  CHECK(store.items_.count("kiwoom/demo") == 1);

  // A login the library's loader refuses, its key still a valid one: logout and replacement go, and say the token
  // of that key may remain.
  const auto refused =
    R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"1","demo":true})";
  publish(kis_demo);
  store.items_["kis/demo"] = refused;
  reply = logout(store, "kis", "demo");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(store.items_.count("kis/demo") == 0);
  CHECK(warning(reply).find("no key could be read from the stored login") != std::string::npos);
  CHECK(warning(reply).find("account") == std::string::npos);
  CHECK(saved(kis_demo));
  store.items_["kis/demo"] = refused;
  reply = login_with(store, "kis", "demo", kis_document(), true);
  replies.push_back(json::serialize(reply.body_));
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(warning(reply).find("no key could be read from the stored login") != std::string::npos);
  CHECK(saved(kis_demo));

  // A broker that saves no access token (Alpaca): with the token folder present, no warning on logout.
  REQUIRE(
    login_with(store, "alpaca", "demo", R"({"key_id":")" + KEY + R"(","secret_key":")" + SECRET + R"("})").exit_ ==
    Exit::OK
  );
  CHECK(store.items_.at("alpaca/demo").find(R"("account_number":"PA0000000001")") != std::string::npos);
  reply = logout(store, "alpaca", "demo");
  REQUIRE(reply.exit_ == Exit::OK);
  CHECK(!reply.body_.contains("token_warning"));
  // An account the broker does not name refuses the login, and nothing is stored.
  {
    auth::LoginRequest refused;
    refused.broker_ = "alpaca";
    refused.env_ = "demo";
    refused.with_secret_ = true;
    refused.discover_ = [](const std::string&) -> std::string {
      throw std::runtime_error("the broker refused the account read (code 40110000)");
    };
    const Input keys(R"({"key_id":")" + KEY + R"(","secret_key":")" + SECRET + R"("})");
    std::ostringstream asked;
    reply = auth::login(refused, keys.fd(), asked, &store);
    CHECK(code(reply) == "auth.account_unread");
    CHECK(store.items_.count("alpaca/demo") == 0);
  }

  // No token folder: nothing to remove, nothing created, no warning.
  {
    const ScopedVariable none("XDG_CACHE_HOME", (dir.path() / "none").string());
    reply = logout(store, "kis", "real");
    CHECK(reply.exit_ == Exit::OK);
    CHECK(!reply.body_.contains("token_warning"));
    CHECK(!std::filesystem::exists(dir.path() / "none"));
  }
  CHECK(saved(kis_real_other));
  for (const auto& text : replies) {
    INFO(text);
    CHECK(text.find("fake-token") == std::string::npos);
    CHECK(text.find(KEY) == std::string::npos);
    CHECK(text.find(SECRET) == std::string::npos);
  }
}

TEST_CASE("the auth commands are in the table, and their replies parse") {
  // The table's own auth commands, each run on a store in memory: no test opens the system's store.
  const ScratchDir dir;
  const ScopedVariable cache("XDG_CACHE_HOME", (dir.path() / "none").string());
  MemoryStore store;
  const auto filter = [](const cmdatl::Invocation& invocation) {
    return auth::LoginFilter{auth::option_of(invocation, "broker"), auth::option_of(invocation, "env")};
  };
  std::vector<cmdatl::Command> commands;
  for (auto command : cmdatl::command_list()) {
    const auto name = cmdatl::join(command.path_);
    if (name == "auth login") {
      command.run_ = [&store](const cmdatl::Invocation& invocation, const cmdatl::Table&, cmdatl::Output& output) {
        auth::LoginRequest request;
        request.broker_ = auth::option_of(invocation, "broker");
        request.env_ = auth::option_of(invocation, "env");
        request.with_secret_ = invocation.has("with-secret");
        // Toss lists its accounts: a stand-in names one, and nothing is sent.
        request.discover_ = [](const std::string&) {
          return std::string("1234567890");
        };
        const Input in(R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"("})");
        return auth::login(request, in.fd(), output.err(), &store);
      };
    } else if (name == "auth status") {
      command.run_ = [&store, filter](const cmdatl::Invocation& invocation, const cmdatl::Table&, cmdatl::Output&) {
        return auth::status(filter(invocation), &store);
      };
    } else if (name == "auth logout") {
      command.run_ =
        [&store, filter](const cmdatl::Invocation& invocation, const cmdatl::Table&, cmdatl::Output& output) {
          const Input in;
          return auth::logout(filter(invocation), in.fd(), output.err(), &store);
        };
    } else {
      continue;
    }
    commands.push_back(std::move(command));
  }
  REQUIRE(commands.size() == 3);
  const cmdatl::Table table(std::move(commands));
  // A reply parses, shows no key or secret, and each field of a success is one its command declares (env is cmdatl's).
  const auto reply = [&table](const std::vector<std::string>& args, int exit) {
    const auto* command = table.resolve(args).command_;
    REQUIRE(command != nullptr);
    const auto ran = run_with(args, table);
    INFO(ran.out_ << ran.err_);
    CHECK(ran.exit_ == exit);
    CHECK(declares(command->path_, ran.exit_, exit == 0 ? "" : code_of(ran.out_)));
    CHECK(ran.out_.find(KEY) == std::string::npos);
    CHECK(ran.out_.find(SECRET) == std::string::npos);
    auto body = reply_of(ran.out_);
    if (exit == 0) {
      for (const auto& field : body) {
        const auto is_field = [&field](const std::pair<std::string, std::string>& declared) {
          return declared.first == field.key();
        };
        INFO(field.key());
        CHECK((field.key() == "env" || std::any_of(command->returns_.begin(), command->returns_.end(), is_field)));
      }
    }
    return body;
  };
  auto status = reply({"auth", "status", "--json"}, 0);
  CHECK(status.at("store").as_string() == "memory");
  CHECK(status.at("logins").as_array().empty());
  CHECK(reply({"auth", "login", "--broker", "toss", "--with-secret", "--json"}, 0).at("broker").as_string() == "toss");
  status = reply({"auth", "status", "--json"}, 0);
  CHECK(status.at("logins").as_array().size() == 1);
  CHECK(status.contains("environment_variables"));
  const auto refused = reply({"auth", "login", "--broker", "toss", "--env", "demo", "--json"}, 2);
  CHECK(refused.at("error").as_object().at("code").as_string() == "usage.bad_value");
  CHECK(
    reply({"auth", "logout", "--broker", "toss", "--env", "real", "--json"}, 0).at("removed").as_string() == "toss/real"
  );
  CHECK(store.items_.empty());
  CHECK(!std::filesystem::exists(dir.path() / "none"));
}

#if !defined(_WIN32)
namespace {

/** @brief A child running `auth login` or `auth logout` on a pseudo-terminal, with a file store. */
class TerminalLogin {
public:
  /**
   * @brief Starts the child on a new pseudo-terminal, as its controlling terminal.
   * @param dir The file store's directory.
   * @param request The login's flags.
   * @param logout Whether to run `auth logout` (with `request`'s broker and environment) instead.
   */
  TerminalLogin(const std::filesystem::path& dir, const auth::LoginRequest& request, bool logout = false) {
    pid_ = ::forkpty(&master_, nullptr, nullptr, nullptr);
    REQUIRE(pid_ >= 0);
    if (pid_ == 0) {
      // A SIGHUP the test runner ignores (nohup) would stay ignored, and the hangup scenario expects it to stop.
      ::signal(SIGHUP, SIG_DFL);
      cmdatl::handle_signals();
      // No token folder: a replaced or removed login has no saved token to remove.
      ::setenv("XDG_CACHE_HOME", (dir / "absent").c_str(), 1);
      termios before{};
      ::tcgetattr(0, &before);
      FileStore store(dir);
      Reply reply;
      if (logout) {
        reply = auth::logout({request.broker_, request.env_}, 0, std::cerr, &store);
      } else {
        // A broker that lists its accounts names one; nothing is sent.
        auto named = request;
        named.discover_ = [](const std::string&) {
          return std::string("1234567890");
        };
        reply = auth::login(named, 0, std::cerr, &store);
      }
      termios now{};
      const bool echo = ::tcgetattr(0, &now) == 0 && (now.c_lflag & ECHO) != 0;
      const bool same = now.c_iflag == before.c_iflag && now.c_oflag == before.c_oflag &&
        now.c_cflag == before.c_cflag && now.c_lflag == before.c_lflag &&
        std::equal(std::begin(now.c_cc), std::end(now.c_cc), std::begin(before.c_cc));
      // What a later reader of the terminal (the shell) would get: typed bytes the login left unread.
      termios raw = now;
      raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
      raw.c_cc[VMIN] = 0;
      raw.c_cc[VTIME] = 0;
      ::tcsetattr(0, TCSANOW, &raw);
      std::size_t left = 0;
      pollfd ready{0, POLLIN, 0};
      while (::poll(&ready, 1, 200) > 0) {
        char byte = 0;
        if (::read(0, &byte, 1) != 1) {
          break;
        }
        ++left;
      }
      std::cerr
        << "\n[echo " << (echo ? "on" : "off") << "] [termios " << (same ? "same" : "changed") << "] [left " << left
        << "] [code " << code(reply) << "]\n"
        << std::flush;
      std::_Exit(static_cast<int>(reply.exit_));
    }
  }

  TerminalLogin(const TerminalLogin&) = delete;
  TerminalLogin& operator=(const TerminalLogin&) = delete;

  /** @brief Kills the child if it is still there, and closes the terminal. */
  ~TerminalLogin() {
    if (pid_ > 0 && !reaped_) {
      ::kill(pid_, SIGKILL);
      ::waitpid(pid_, nullptr, 0);
    }
    ::close(master_);
  }

  /**
   * @brief Reads the terminal until a text appears (10 s at most).
   * @param text The text.
   * @return Whether it appeared.
   */
  bool wait_for(const std::string& text) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (transcript_.find(text, cursor_) == std::string::npos) {
      if (std::chrono::steady_clock::now() > until || !read_some(100)) {
        if (std::chrono::steady_clock::now() > until) {
          return false;
        }
      }
    }
    cursor_ = transcript_.find(text, cursor_) + text.size();
    return true;
  }

  /**
   * @brief Types a line.
   * @param line The line, without its line break.
   */
  void type(const std::string& line) {
    const auto text = line + "\n";
    REQUIRE(::write(master_, text.data(), text.size()) == static_cast<ssize_t>(text.size()));
  }

  /**
   * @brief Types raw bytes (a control character).
   * @param bytes The bytes.
   */
  void press(const std::string& bytes) {
    REQUIRE(::write(master_, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  }

  /**
   * @brief Sends the child a signal.
   * @param sig The signal.
   */
  void signal(int sig) {
    ::kill(pid_, sig);
  }

  /**
   * @brief Waits for the child to end, reading the rest of its output.
   * @return Its exit code, or -1 if it did not exit normally.
   */
  int finish() {
    int status = 0;
    for (;;) {
      read_some(50);
      const auto done = ::waitpid(pid_, &status, WNOHANG);
      if (done == pid_) {
        break;
      }
    }
    reaped_ = true;
    while (read_some(50)) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }

  /**
   * @brief Everything the terminal showed.
   * @return The text.
   */
  const std::string& transcript() const noexcept {
    return transcript_;
  }

private:
  int master_{-1};
  pid_t pid_{-1};
  bool reaped_{false};
  std::string transcript_;
  std::size_t cursor_{0};

  bool read_some(int wait_ms) {
    pollfd ready{master_, POLLIN, 0};
    if (::poll(&ready, 1, wait_ms) <= 0) {
      return false;
    }
    char buffer[512];
    const auto got = ::read(master_, buffer, sizeof buffer);
    if (got <= 0) {
      return false;
    }
    transcript_.append(buffer, static_cast<std::size_t>(got));
    return true;
  }
};

/**
 * @brief The prompts a transcript shows, in order: each line ending in `: ` or `? `, and each numbered choice's
 *   question, as written in the test, not taken from the broker entries.
 * @param transcript The transcript.
 * @param expected The prompts expected, in order.
 * @return Whether they appear in that order and no other prompt appears.
 */
bool asks_exactly(const std::string& transcript, const std::vector<std::string>& expected) {
  const std::vector<std::string> every{
    "Which broker?", "Which environment?", "Type real to go on: ", "Replace it? [y/N] ",
    "App key: ", "App secret: ", "Account number (8 digits): ", "Account product code (2 digits, Enter for 01): ",
    "Secret key: ", "Client id: ", "Client secret: ", "HTS ID, for the order stream (Enter to leave it out): "
  };
  std::vector<std::pair<std::size_t, std::string>> found;
  for (const auto& prompt : every) {
    for (auto at = transcript.find(prompt); at != std::string::npos; at = transcript.find(prompt, at + 1)) {
      found.emplace_back(at, prompt);
    }
  }
  std::sort(found.begin(), found.end());
  std::vector<std::string> asked;
  for (const auto& entry : found) {
    asked.push_back(entry.second);
  }
  INFO(transcript);
  return asked == expected;
}

} // namespace

TEST_CASE("auth login on a terminal asks only what the chosen broker needs") {
  const Watchdog watchdog("terminal login", 60);
  SECTION("KIS: the environment, the keys and the account, the product code defaulting on Enter, no HTS ID") {
    const ScratchDir dir;
    TerminalLogin child(dir.path(), {});
    REQUIRE(child.wait_for("Choose 1-6: "));
    child.type("1");
    REQUIRE(child.wait_for("Choose 1-2: "));
    child.type("");
    REQUIRE(child.wait_for("App key: "));
    child.type(KEY);
    REQUIRE(child.wait_for("App secret: "));
    child.type(SECRET);
    REQUIRE(child.wait_for("Account number (8 digits): "));
    child.type("12345678");
    REQUIRE(child.wait_for("Enter for 01): "));
    child.type("");
    REQUIRE(child.wait_for("(Enter to leave it out): "));
    child.type("");
    CHECK(child.finish() == 0);
    CHECK(asks_exactly(
      child.transcript(),
      {"Which broker?", "Which environment?", "App key: ", "App secret: ", "Account number (8 digits): ",
        "Account product code (2 digits, Enter for 01): ", "HTS ID, for the order stream (Enter to leave it out): "}
    ));
    // The secret was typed with echo off: the terminal never showed it.
    CHECK(child.transcript().find(SECRET) == std::string::npos);
    CHECK(child.transcript().find(KEY) != std::string::npos);
    CHECK(child.transcript().find("[echo on]") != std::string::npos);
    CHECK(
      slurp(dir.path() / "kis_demo") ==
      R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"12345678","demo":true})"
    );
  }
  SECTION("KIS: an HTS ID given is read without echo and kept") {
    const ScratchDir dir;
    auth::LoginRequest request;
    request.broker_ = "kis";
    request.env_ = "demo";
    TerminalLogin child(dir.path(), request);
    for (
      const auto& [prompt, answer] : std::vector<std::pair<std::string, std::string>>{
        {"App key: ", KEY}, {"App secret: ", SECRET}, {"(8 digits): ", "12345678"}, {"Enter for 01): ", ""},
        {"(Enter to leave it out): ", HTS_ID}
      }
    ) {
      REQUIRE(child.wait_for(prompt));
      child.type(answer);
    }
    CHECK(child.finish() == 0);
    CHECK(child.transcript().find(HTS_ID) == std::string::npos);
    CHECK(
      slurp(dir.path() / "kis_demo") ==
      R"({"app_key":")" + KEY + R"(","app_secret":")" + SECRET + R"(","account_number":"12345678","hts_id":")" +
        HTS_ID + R"(","demo":true})"
    );
  }
  SECTION("Kiwoom: the environment and the keys; the account is asked of Kiwoom") {
    const ScratchDir dir;
    TerminalLogin child(dir.path(), {});
    REQUIRE(child.wait_for("Choose 1-6: "));
    child.type("2");
    REQUIRE(child.wait_for("Choose 1-2: "));
    child.type("2");
    REQUIRE(child.wait_for("Type real to go on: "));
    child.type("real");
    REQUIRE(child.wait_for("App key: "));
    child.type(KEY);
    REQUIRE(child.wait_for("Secret key: "));
    child.type(SECRET);
    CHECK(child.finish() == 0);
    CHECK(asks_exactly(
      child.transcript(), {"Which broker?", "Which environment?", "Type real to go on: ", "App key: ", "Secret key: "}
    ));
    CHECK(
      slurp(dir.path() / "kiwoom_real") ==
      R"({"appkey":")" + KEY + R"(","secretkey":")" + SECRET + R"(","demo":false,"account_number":"1234567890"})"
    );
  }
  SECTION("Toss: no environment, and the account from Toss") {
    const ScratchDir dir;
    auth::LoginRequest request;
    request.discover_ = [](const std::string&) {
      return std::string("1234567890");
    };
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("Choose 1-6: "));
    child.type("3");
    REQUIRE(child.wait_for("Client id: "));
    child.type(KEY);
    REQUIRE(child.wait_for("Client secret: "));
    child.type(SECRET);
    CHECK(child.finish() == 0);
    CHECK(asks_exactly(child.transcript(), {"Which broker?", "Client id: ", "Client secret: "}));
    CHECK(
      slurp(dir.path() / "toss_real") ==
      R"({"client_id":")" + KEY + R"(","client_secret":")" + SECRET + R"(","account_number":"1234567890"})"
    );
  }
  SECTION("flags skip their questions") {
    const ScratchDir dir;
    auth::LoginRequest request;
    request.broker_ = "kiwoom";
    request.env_ = "demo";
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("App key: "));
    child.type(KEY);
    REQUIRE(child.wait_for("Secret key: "));
    child.type(SECRET);
    CHECK(child.finish() == 0);
    CHECK(asks_exactly(child.transcript(), {"App key: ", "Secret key: "}));
  }
  SECTION("a stored login is replaced only when the answer is yes") {
    const ScratchDir dir;
    spit(dir.path() / "toss_real", "old");
    auth::LoginRequest request;
    request.broker_ = "toss";
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("Replace it? [y/N] "));
    child.type("");
    CHECK(child.finish() == 1);
    CHECK(child.transcript().find("[code auth.exists]") != std::string::npos);
    CHECK(slurp(dir.path() / "toss_real") == "old");
  }
  SECTION("real not typed stores nothing") {
    const ScratchDir dir;
    auth::LoginRequest request;
    request.broker_ = "kis";
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("Choose 1-2: "));
    child.type("2");
    REQUIRE(child.wait_for("Type real to go on: "));
    child.type("yes");
    CHECK(child.finish() == 1);
    CHECK(child.transcript().find("[code auth.not_confirmed]") != std::string::npos);
    CHECK(std::filesystem::is_empty(dir.path()));
  }
}

TEST_CASE("auth login on a terminal stops on a signal or the end of input, echo restored and nothing stored") {
  const Watchdog watchdog("terminal signals", 60);
  auth::LoginRequest request;
  request.broker_ = "kiwoom";
  request.env_ = "demo";
  for (const std::string how : {"ctrl-c", "sigint", "sigterm", "sighup"}) {
    INFO(how);
    const ScratchDir dir;
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("App key: "));
    child.type(KEY);
    REQUIRE(child.wait_for("Secret key: "));
    if (how == "ctrl-c") {
      child.press("\x03");
    } else {
      child.signal(how == "sigint" ? SIGINT : (how == "sigterm" ? SIGTERM : SIGHUP));
    }
    CHECK(child.finish() == 130);
    CHECK(child.transcript().find("[echo on] [termios same] [left 0]") != std::string::npos);
    CHECK(child.transcript().find("[code interrupted]") != std::string::npos);
    CHECK(std::filesystem::is_empty(dir.path()));
  }
  SECTION("a secret half typed when a signal arrives is discarded, not left for the shell") {
    for (const int sig : {SIGTERM, SIGINT, SIGHUP}) {
      INFO(sig);
      const ScratchDir dir;
      TerminalLogin child(dir.path(), request);
      REQUIRE(child.wait_for("App key: "));
      child.type(KEY);
      REQUIRE(child.wait_for("Secret key: "));
      child.press(SECRET);
      // The bytes reach the terminal's input queue before the signal; the login has not read them (no line break).
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      child.signal(sig);
      CHECK(child.finish() == 130);
      CHECK(child.transcript().find("[echo on] [termios same] [left 0]") != std::string::npos);
      CHECK(child.transcript().find(SECRET) == std::string::npos);
      CHECK(std::filesystem::is_empty(dir.path()));
    }
  }
  SECTION("the end of input at a hidden prompt") {
    const ScratchDir dir;
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("App key: "));
    child.type(KEY);
    REQUIRE(child.wait_for("Secret key: "));
    child.press("\x04");
    CHECK(child.finish() == 1);
    CHECK(child.transcript().find("[echo on] [termios same]") != std::string::npos);
    CHECK(child.transcript().find("[code auth.no_answer]") != std::string::npos);
    CHECK(std::filesystem::is_empty(dir.path()));
  }
  SECTION("a signal at a visible prompt and at a choice") {
    for (const bool choice : {false, true}) {
      INFO(choice);
      const ScratchDir dir;
      TerminalLogin child(dir.path(), choice ? auth::LoginRequest{} : request);
      REQUIRE(child.wait_for(choice ? "Choose 1-6: " : "App key: "));
      child.press("half");
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      child.signal(SIGTERM);
      CHECK(child.finish() == 130);
      CHECK(child.transcript().find("[echo on] [termios same] [left 0]") != std::string::npos);
      CHECK(std::filesystem::is_empty(dir.path()));
    }
  }
  SECTION("the end of input at a prompt") {
    const ScratchDir dir;
    TerminalLogin child(dir.path(), request);
    REQUIRE(child.wait_for("App key: "));
    child.press("\x04");
    CHECK(child.finish() == 1);
    CHECK(child.transcript().find("[code auth.no_answer]") != std::string::npos);
    CHECK(std::filesystem::is_empty(dir.path()));
  }
  SECTION("a choice that is not one") {
    const ScratchDir dir;
    TerminalLogin child(dir.path(), {});
    REQUIRE(child.wait_for("Choose 1-6: "));
    child.type("9");
    CHECK(child.finish() == 2);
    CHECK(child.transcript().find("[code usage.bad_value]") != std::string::npos);
  }
  SECTION("logout asks which login when several match") {
    const ScratchDir dir;
    spit(dir.path() / "kis_demo", "{}");
    spit(dir.path() / "kis_real", "{}");
    auth::LoginRequest which;
    which.broker_ = "kis";
    TerminalLogin child(dir.path(), which, true);
    REQUIRE(child.wait_for("Choose 1-2: "));
    child.type("2");
    CHECK(child.finish() == 0);
    CHECK(std::filesystem::exists(dir.path() / "kis_demo"));
    CHECK_FALSE(std::filesystem::exists(dir.path() / "kis_real"));
  }
}
#endif

TEST_CASE("no auth reply or prompt repeats a key or a secret") {
  // Runs after the cases above in declaration order; it also produces its own outcomes, so it holds alone.
  MemoryStore store;
  login_with(store, "kis", "demo", kis_document());
  login_with(store, "kis", "demo", kis_document());
  login_with(store, "kis", "demo", "garbage " + SECRET);
  login_with(store, "toss", "", R"({")" + SECRET + R"(":1})");
  login_with(store, "kis", "real", kis_document(R"(,"demo":false,"hts_id":")" + HTS_ID + R"(")"));
  seen().push_back(json::serialize(auth::status({}, &store).body_));
  REQUIRE_FALSE(seen().empty());
  for (const auto& text : seen()) {
    INFO(text);
    CHECK(text.find(SECRET) == std::string::npos);
    CHECK(text.find(KEY) == std::string::npos);
    CHECK(text.find(HTS_ID) == std::string::npos);
  }
}
