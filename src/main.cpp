#include <cmdatl/cmdatl>

#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace cmdatl {
/** @brief Runs an account command on a built-in broker's account. */
Reply builtin_account_command(const Command&, const Invocation&, const ConfigSnapshot&, Output&);
/** @brief Which account a login's keys trade. */
std::string builtin_discover_account(std::string_view word, const std::string& login);
/** @brief The same for a login from the environment. */
std::string builtin_discover_env_account(std::string_view word, const std::string& login);
} // namespace cmdatl

/**
 * @brief cmdatl's entry point.
 * @param argc The number of arguments.
 * @param argv The arguments.
 * @return The exit code.
 */
int main(int argc, char** argv) {
  // SIGINT and SIGTERM stop a command's child and still give a reply; a closed output fails through its stream.
  cmdatl::handle_signals();
  // An exception reaching here was thrown before any command started, so nothing was sent.
  try {
    // The brokers' variables are taken before any thread or child.
    cmdatl::auth::env_logins() = cmdatl::auth::take_env_logins();
    cmdatl::auth::env_logins().discover_ = cmdatl::builtin_discover_env_account;
    const std::vector<std::string> args(argv + 1, argv + argc);
    cmdatl::auth::account_discoverer() = cmdatl::builtin_discover_account;
    return cmdatl::run(args, std::cout, std::cerr, cmdatl::sys::is_terminal(1), cmdatl::builtin_account_command);
  } catch (const std::exception& e) {
    std::cerr << "cmdatl: internal error: " << e.what() << "\n";
  } catch (...) {
    std::cerr << "cmdatl: internal error\n";
  }
  return 1;
}
