// Fractions of a share in the order commands: the command path on Alpaca's client, against a loopback server standing in
// for Alpaca. Every login here is made up.

#include "./broker-support.hpp"
#include "./local_https_server.hpp"

#include <algotradelib/alpaca>

#include <catch2/catch_test_macros.hpp>

#include <boost/json.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace algotradelib::alpaca {

/** @brief The Alpaca client's test access, defined here as the library's own tests define it. */
struct AlpacaClientTestAccess {
  /**
   * @brief Points a client at a loopback server, unpaced, with its clock at one instant.
   * @param client The client.
   * @param context The TLS context trusting the server.
   * @param port The server's port.
   * @param now The instant.
   */
  static void connect(
    AlpacaBlockingClient& client, boost::asio::ssl::context& context, const std::string& port,
    std::chrono::system_clock::time_point now
  ) {
    client.trading_ =
      std::make_shared<network::AsyncHttpClient>(client.ioc_.get_executor(), context, "localhost", port);
    client.data_ = client.trading_;
    client.clock_ = [now] {
      return now;
    };
  }
};

} // namespace algotradelib::alpaca

namespace {

namespace json = boost::json;
namespace alpaca = algotradelib::alpaca;
using broker_support::run_on;
using support::Recorded;
using support::reply_of;
using support::Scripted;

/** @brief An Alpaca account holding SPY at 700 dollars, in the regular session of 2026-11-20. */
struct AlpacaSetup {
  /** @brief The instant of every clock. */
  cmdatl::Clock::time_point now_ = *algotradelib::parse_iso8601_timestamp("2026-11-20T15:00:00Z");
  /** @brief The server. */
  support::LocalHttpsServer server_;
  /** @brief The TLS context. */
  boost::asio::ssl::context context_{boost::asio::ssl::context::tls_client};
  /** @brief The session. */
  std::unique_ptr<algotradelib::BlockingSession<alpaca::AlpacaBlockingClient>> session_;

  /** @brief Alpaca's row of a holding of SPY. @param held The shares. @return The row. */
  static std::string position(const std::string& held) {
    return R"({"symbol":"SPY","asset_class":"us_equity","side":"long","qty":")" + held + R"(","qty_available":")" +
      held + R"(","avg_entry_price":"700","current_price":"700","cost_basis":"1","market_value":"1",)" +
      R"("unrealized_pl":"0","unrealized_plpc":"0"})";
  }

  /**
   * @brief Scripts the account.
   * @param held The shares held.
   * @param fractional The client's `fractional_`, which cmdatl's setup sets for an order command.
   * @param fractionable Whether Alpaca calls the stock fractionable.
   */
  AlpacaSetup(const std::string& held, bool fractional, bool fractionable = true) {
    server_.script("/v2/positions", 200, "[" + position(held) + "]");
    server_.script("/v2/positions/SPY", 200, position(held));
    server_.script(
      "/v2/assets/SPY", 200,
      std::string(R"({"class":"us_equity","exchange":"ARCA","symbol":"SPY","name":"SPY","status":"active",)") +
        R"("tradable":true,"fractionable":)" + (fractionable ? "true}" : "false}")
    );
    server_.script("/v2/stocks/SPY/trades/latest", 200, R"({"trade":{"p":700,"t":"2026-11-20T14:59:59Z"}})");
    server_.script(
      "/v3/calendar/XNYS", 200,
      R"({"calendar":[{"date":"2026-11-20","pre_start":"2026-11-20T09:00:00Z","pre_end":"2026-11-20T14:30:00Z",)"
      R"("core_start":"2026-11-20T14:30:00Z","core_end":"2026-11-20T21:00:00Z",)"
      R"("post_start":"2026-11-20T21:00:00Z","post_end":"2026-11-21T01:00:00Z"}]})"
    );
    server_.script(
      "/v3/clock", 200, R"({"clocks":[{"is_market_day":true,"market":{"acronym":"NYSE","mic":"XNYS"},"phase":"core"}]})"
    );
    server_.respond("/v2/orders", [](const Recorded& request, std::size_t) {
      return Scripted{200, request.method_ == "POST" ? R"({"id":"b0b0","status":"accepted"})" : "[]", {}};
    });
    support::trust_localhost_certificate(context_);
    alpaca::AlpacaConfig config;
    config.from_json_text(R"({"key_id":"made-up-key","secret_key":"MADE-UP-DEMO-SECRET"})", "a test");
    config.fractional_ = fractional;
    auto client = std::make_shared<alpaca::AlpacaBlockingClient>(context_, config);
    alpaca::AlpacaClientTestAccess::connect(*client, context_, server_.port(), now_);
    session_ = std::make_unique<algotradelib::BlockingSession<alpaca::AlpacaBlockingClient>>(
      std::move(client), alpaca::AlpacaAccount{}
    );
  }

  /** @brief Takes the operator file's account. @return No refusal. */
  std::optional<cmdatl::Reply> identify(const cmdatl::OperatorConfig&, cmdatl::OperatorConfig&) {
    return std::nullopt;
  }
  /** @brief The session. @return It. */
  auto& trading() {
    return *session_;
  }
  /** @brief The session. @return It. */
  auto& market() {
    return *session_;
  }
  /** @brief The clock. @return The instant. */
  cmdatl::Clock::time_point now() {
    return now_;
  }
  /** @brief No stop. @return `false`. */
  bool stopped() {
    return false;
  }

  /**
   * @brief Plans a target at 700 dollars and places the plan.
   * @param target The target, as typed.
   * @return The two replies.
   */
  std::pair<json::object, json::object> trade(const std::string& target) {
    const auto planned = run_on(*this, {"order", "plan", "SPY", "--target", target, "--limit", "700"});
    INFO(planned.out_);
    REQUIRE(planned.exit_ == 0);
    auto plan = reply_of(planned.out_);
    REQUIRE(plan.contains("plan_id"));
    const auto placed = run_on(*this, {"order", "place", std::string(plan.at("plan_id").as_string())});
    INFO(placed.out_);
    REQUIRE(placed.exit_ == 0);
    return {std::move(plan), reply_of(placed.out_)};
  }

  /**
   * @brief Plans a target at 700 dollars and places the plan, the holding changing after the placement's snapshot.
   * @param target The target, as typed.
   * @param before The shares held until then.
   * @param after The shares held from then on.
   * @return The placement's exit and reply.
   */
  std::pair<int, json::object> trade_moved(
    const std::string& target, const std::string& before, const std::string& after
  ) {
    const auto planned = run_on(*this, {"order", "plan", "SPY", "--target", target, "--limit", "700"});
    INFO(planned.out_);
    REQUIRE(planned.exit_ == 0);
    // The placement's check and its snapshot read the holdings first, then the send.
    server_.respond("/v2/positions", [before, after](const Recorded&, std::size_t read) {
      return Scripted{200, "[" + position(read <= 2 ? before : after) + "]", {}};
    });
    const auto placed =
      run_on(*this, {"order", "place", std::string(reply_of(planned.out_).at("plan_id").as_string())});
    UNSCOPED_INFO(placed.out_);
    return {placed.exit_, reply_of(placed.out_)};
  }

  /** @brief The orders sent, each as its body without the journal's id. @return The bodies. */
  std::vector<json::object> sent() const {
    std::vector<json::object> bodies;
    for (const auto& request : server_.requests("/v2/orders")) {
      if (request.method_ == "POST") {
        bodies.push_back(json::parse(request.body_).as_object());
        bodies.back().erase("client_order_id");
      }
    }
    return bodies;
  }
};

/** @brief An operator file naming the account, armed. */
struct AlpacaFixture {
  /** @brief The operator's file and state root. */
  support::PaperFixture paper_;

  AlpacaFixture() {
    paper_.write_config(
      "[account]\nbroker = \"alpaca\"\nenv = \"demo\"\nnumber = \"PA0000000001\"\n\n[limits]\nsymbols = [\"SPY\"]\n"
      "position = { SPY = \"20.5\" }\norder_value = 50000\ndaily_orders = 3\n"
    );
    paper_.arm();
  }
};

} // namespace

TEST_CASE("on an Alpaca account a whole target sends the request it sent before fractions") {
  std::vector<std::vector<json::object>> sent;
  for (const bool fractional : {false, true}) {
    const AlpacaFixture fixture;
    AlpacaSetup setup("20", fractional);
    const auto [plan, placed] = setup.trade("10");
    CHECK(plan.at("quantity") == "10");
    CHECK(placed.at("order").at("quantity") == "10");
    sent.push_back(setup.sent());
  }
  REQUIRE(sent[0].size() == 1);
  CHECK(
    sent[0][0] ==
    json::parse(
      R"({"symbol":"SPY","qty":"10","side":"sell","type":"limit","time_in_force":"day",)"
      R"("limit_price":"700"})"
    )
  );
  CHECK(sent[1] == sent[0]);
}

TEST_CASE("an order command trades a fraction of a share where the target has a decimal point") {
  {
    const AlpacaFixture fixture;
    AlpacaSetup setup("10.75", true);
    const auto whole = run_on(setup, {"order", "plan", "SPY", "--target", "10", "--limit", "700"});
    CHECK(whole.exit_ == 3);
    CHECK(reply_of(whole.out_).at("error").at("code") == "refused.fractional_holding");
    const auto over = run_on(setup, {"order", "plan", "SPY", "--target", "20.500000001", "--limit", "700"});
    CHECK(over.exit_ == 3);
    CHECK(reply_of(over.out_).at("error").at("code") == "refused.position_limit");
    const auto [plan, placed] = setup.trade("10.25");
    CHECK(plan.at("would") == "sell");
    CHECK(plan.at("quantity") == "0.5");
    CHECK(placed.at("order").at("quantity") == "0.5");
    REQUIRE(setup.sent().size() == 1);
    CHECK(setup.sent()[0].at("qty") == "0.5");
  }
  // A stock Alpaca trades whole: less than a share from the target is met, and nothing is sent.
  const AlpacaFixture fixture;
  AlpacaSetup setup("10.75", true, false);
  const auto met = run_on(setup, {"order", "plan", "SPY", "--target", "10.0", "--limit", "700"});
  INFO(met.out_);
  CHECK(met.exit_ == 0);
  CHECK(reply_of(met.out_).at("reason") == "met");
  CHECK(setup.sent().empty());
}

TEST_CASE("a placement whose holding changed after its snapshot sends no fraction that was not asked for") {
  SECTION("less than one step from the target") {
    const AlpacaFixture fixture;
    AlpacaSetup setup("12", true, false);
    const auto [exit, placed] = setup.trade_moved("10.5", "12", "11");
    CHECK(exit == 0);
    CHECK(placed.at("reason") == "met");
    CHECK(setup.sent().empty());
  }
  SECTION("a fraction, with a target typed whole") {
    const AlpacaFixture fixture;
    AlpacaSetup setup("20", true);
    const auto [exit, placed] = setup.trade_moved("10", "20", "19.75");
    CHECK(exit == 3);
    CHECK(placed.at("error").at("code") == "refused.fractional_holding");
    CHECK(setup.sent().empty());
  }
}
