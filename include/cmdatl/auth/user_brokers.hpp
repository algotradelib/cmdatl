#pragma once

// A broker or data vendor cmdatl was not built for: a folder the user keeps where they like (in a project, or in a git
// submodule of one), named by its path: `bars.adapter` in a run spec, `account.adapter` in the operator's file,
// `--adapter` for `auth login`.
//
// The folder holds `broker.toml` (what `auth login` asks, and the options its adapter takes) and `adapter.hpp` (the C++
// a run's or a backtest's driver compiles). It is native code: the checks here keep other users from replacing it (every file and directory in it
// owned by the user and not writable by group or others, no link; every directory on the way to it owned by the user
// or root, and not writable by others unless its sticky bit is set), they do not confine it. A built-in name cannot be
// taken.

#include "../core/options.hpp"
#include "../core/reply.hpp"
#include "../core/runs.hpp"
#include "../core/toml.hpp"
#include "../system/files.hpp"
#include "./brokers.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cmdatl {
namespace auth {

/** @brief The most bytes `broker.toml` may hold. */
inline constexpr std::size_t MAX_BROKER_TOML_BYTES = 64u << 10;
/** @brief The most entries (files and directories) a broker folder may hold. */
inline constexpr std::size_t MAX_ADAPTER_ENTRIES = 1000;
/** @brief The deepest a broker folder may nest. */
inline constexpr int MAX_ADAPTER_DEPTH = 8;
/** @brief The most bytes a broker folder's files may hold together. */
inline constexpr std::uint64_t MAX_ADAPTER_BYTES = 16ull << 20;
/** @brief The most fields a login may have. */
inline constexpr std::size_t MAX_BROKER_FIELDS = 16;

/** @brief What finding a broker by name found. */
enum class BrokerFound {
  /** @brief A built-in broker. */
  BUILT_IN,
  /** @brief A broker folder, read and trusted. */
  FOLDER,
  /** @brief Neither: no built-in broker of that name, or no folder at the path. */
  NOT_FOUND,
  /** @brief A folder whose `broker.toml` cannot be read or is refused. */
  INVALID,
  /** @brief A folder another user could change. */
  UNSAFE,
};

/** @brief A broker folder's files as read once: what a driver's build compiles, whatever the folder holds later. */
struct AdapterSnapshot {
  /** @brief The broker's name. */
  std::string name_;
  /** @brief The folder, absolute and canonical. */
  std::string folder_;
  /** @brief Each file's path relative to the folder, and its bytes, sorted by path. */
  std::vector<std::pair<std::string, std::string>> files_;
  bool spec_{false};
};

/** @brief A broker folder, read. */
struct UserBroker {
  /** @brief Its entry, as `auth login` reads it; `read_` is null: the document is stored unchecked. */
  Broker entry_;
  /** @brief The folder, absolute and canonical: what a login is bound to. */
  std::filesystem::path folder_;
  /** @brief A market-data vendor: a bar source, never an account. */
  bool data_only_{false};
  /** @brief Its files, read once with `broker.toml`: the bytes checked are the bytes compiled. */
  AdapterSnapshot snapshot_;
  /** @brief The options its adapter takes (`[[options]]`). */
  std::vector<options::Declared> options_;
  std::string market_;
  bool demo_needs_real_market_data_{false};
};

using SpecReader =
  std::function<std::optional<Reply>(const std::string& written, const std::string& bytes, UserBroker& out)>;

/** @brief A broker found by name and, for a broker folder, its path. */
struct BrokerLookup {
  /** @brief What was found. */
  BrokerFound found_{BrokerFound::NOT_FOUND};
  /** @brief The built-in broker, for `BUILT_IN`. */
  const Broker* built_in_{nullptr};
  /** @brief The folder, for `FOLDER`. */
  std::optional<UserBroker> folder_;
  /** @brief Why not, for `NOT_FOUND`, `INVALID` and `UNSAFE`: a path and a rule, never a file's content. */
  std::string problem_;
  std::optional<Reply> refusal_;

  /**
   * @brief The broker's entry.
   * @return It, or null when none was found.
   */
  const Broker* broker() const {
    return built_in_ != nullptr ? built_in_ : folder_ ? &folder_->entry_ : nullptr;
  }
};

/**
 * @brief Whether a text holds no control character: it goes to a terminal as a prompt or a name.
 * @param text The text.
 * @return Whether it holds none.
 */
inline bool printable(const std::string& text) {
  return std::none_of(text.begin(), text.end(), [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return u < 0x20 || u == 0x7f;
  });
}

/**
 * @brief Reads a folder's `broker.toml` into an entry and its options' declarations, strictly: an unknown key, a wrong
 *   type, an empty or unprintable string, or a rule broken is refused with its line and column.
 * @param name The broker's name.
 * @param text The file's text.
 * @param out The broker read.
 * @return The refusal's message, naming the line and column, or none.
 */
inline std::optional<std::string> read_broker_toml(const std::string& name, const std::string& text, UserBroker& out) {
  using config_detail::Refusal;
  using config_detail::refuse;
  using config_detail::type_name;
  const auto at = [](const Refusal& refusal) {
    return std::to_string(refusal.at_.line) + ":" + std::to_string(refusal.at_.column) + ": " + refusal.message_;
  };
  if (auto deep = config_detail::nesting_refusal(text)) {
    return at(*deep);
  }
  if (auto foreign = config_detail::non_ascii_refusal(text)) {
    return at(*foreign);
  }
  toml::table root;
  try {
    root = toml::parse(std::string_view(text));
  } catch (const TomlInvariant& error) {
    return std::string("not TOML this version reads (") + error.what() + ")";
  } catch (const toml::parse_error& error) {
    return std::to_string(error.source().begin.line) + ":" + std::to_string(error.source().begin.column) +
      ": not valid TOML: " + std::string(error.description());
  }
  if (
    auto bad = config_detail::only_keys(root, "", {"display", "demo", "data_only", "variables", "fields", "options"})
  ) {
    return at(*bad);
  }
  const auto text_of =
    [&](
      const toml::table& table, const char* key, const std::string& label, bool required,
      std::optional<std::string>& value
    ) -> std::optional<Refusal> {
    if (auto bad = config_detail::string_of(table, key, label, value)) {
      return bad;
    }
    if (!value) {
      if (required) {
        return refuse(table.source(), label + " is needed");
      }
      return std::nullopt;
    }
    if (value->empty() || value->size() > 200 || !printable(*value)) {
      return refuse(table.get(key)->source(), label + " must be 1 to 200 printable characters");
    }
    return std::nullopt;
  };
  const auto flag_of =
    [&](const toml::table& table, const char* key, const std::string& label, bool& value) -> std::optional<Refusal> {
    const auto* node = table.get(key);
    if (node == nullptr) {
      return std::nullopt;
    }
    if (node->as_boolean() == nullptr) {
      return refuse(node->source(), label + " must be true or false, not " + type_name(*node));
    }
    value = node->as_boolean()->get();
    return std::nullopt;
  };
  UserBroker broker;
  broker.entry_.name_ = name;
  std::optional<std::string> display;
  if (auto bad = text_of(root, "display", "display", true, display)) {
    return at(*bad);
  }
  broker.entry_.display_ = *display;
  if (auto bad = flag_of(root, "demo", "demo", broker.entry_.has_demo_)) {
    return at(*bad);
  }
  if (auto bad = flag_of(root, "data_only", "data_only", broker.data_only_)) {
    return at(*bad);
  }
  const auto name_part = [](const std::string& text) {
    return text[0] >= 'A' && text[0] <= 'Z' &&
      text.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
  };
  std::optional<std::string> prefix;
  if (auto bad = text_of(root, "variables", "variables", false, prefix)) {
    return at(*bad);
  }
  if (prefix && !name_part(*prefix)) {
    return at(refuse(root.get("variables")->source(), "variables must be a capital, then capitals, digits or '_'"));
  }
  const auto* fields = root.get("fields");
  if (fields == nullptr) {
    return at(refuse(root.source(), "the file needs [[fields]], what a login asks"));
  }
  const auto* list = fields->as_array();
  if (list == nullptr || list->empty() || list->size() > MAX_BROKER_FIELDS) {
    return at(
      refuse(fields->source(), "fields must be 1 to " + std::to_string(MAX_BROKER_FIELDS) + " [[fields]] tables")
    );
  }
  std::set<std::string> seen;
  std::set<std::string> variables;
  std::optional<Refusal> unnamed;
  for (const auto& node : *list) {
    const auto* field = node.as_table();
    if (field == nullptr) {
      return at(refuse(node.source(), "each of fields must be a table, not " + type_name(node)));
    }
    if (auto bad = config_detail::only_keys(*field, "fields", {"name", "prompt", "secret", "default", "variable"})) {
      return at(*bad);
    }
    BrokerField out;
    std::optional<std::string> value;
    if (auto bad = text_of(*field, "name", "fields.name", true, value)) {
      return at(*bad);
    }
    const auto& key = *value;
    if (!options::identifier(key) || key == "demo") {
      return at(refuse(
        field->get("name")->source(),
        "fields.name must be a letter or '_', then letters, digits or '_' (64 at most), "
        "and not demo"
      ));
    }
    if (!seen.insert(key).second) {
      return at(refuse(field->get("name")->source(), "fields.name " + key + " is given twice"));
    }
    out.json_ = key;
    value = std::nullopt;
    if (auto bad = text_of(*field, "prompt", "fields.prompt", true, value)) {
      return at(*bad);
    }
    out.prompt_ = *value;
    if (auto bad = flag_of(*field, "secret", "fields.secret", out.secret_)) {
      return at(*bad);
    }
    value = std::nullopt;
    if (auto bad = text_of(*field, "default", "fields.default", false, value)) {
      return at(*bad);
    }
    if (out.secret_ && value) {
      return at(refuse(field->source(), "a secret field has no default: remove it"));
    }
    out.default_ = value;
    value = std::nullopt;
    if (auto bad = text_of(*field, "variable", "fields.variable", false, value)) {
      return at(*bad);
    }
    if (value) {
      const auto& where = field->get("variable")->source();
      if (!prefix) {
        return at(refuse(where, "fields.variable needs variables, the names' prefix, at the top"));
      }
      if (!name_part(*value)) {
        return at(refuse(where, "fields.variable must be a capital, then capitals, digits or '_'"));
      }
      out.real_variable_ = *prefix + "_" + *value;
      out.demo_variable_ = broker.entry_.has_demo_ ? *prefix + "_DEMO_" + *value : "";
      for (const auto& variable : {out.real_variable_, out.demo_variable_}) {
        if (!variable.empty() && !variables.insert(variable).second) {
          return at(refuse(where, "the variable " + variable + " is given twice"));
        }
      }
    } else if (prefix && !out.default_ && !unnamed) {
      unnamed = refuse(field->source(), "the field " + out.json_ + " needs a variable, as another field has one");
    }
    broker.entry_.fields_.push_back(std::move(out));
  }
  if (prefix && variables.empty()) {
    return at(refuse(root.get("variables")->source(), "variables needs a field with variable"));
  }
  if (unnamed) {
    return at(*unnamed);
  }
  if (auto bad = options::read_declared(root, seen, broker.options_)) {
    return at(*bad);
  }
  out = std::move(broker);
  return std::nullopt;
}

} // namespace auth
} // namespace cmdatl

#if defined(_WIN32)
#include "./user_brokers_windows.hpp"
#else
#include "./user_brokers_posix.hpp"
#endif

namespace cmdatl {
namespace auth {

/**
 * @brief Finds a broker: a built-in one by name, else the broker folder at a path, checked (the directories on the way
 *   to it, then the folder's tree) and read once: `broker.toml` is read from the same snapshot that is compiled.
 * @param name The name.
 * @param adapter The folder's path, absolute and as written, for a name that is not built-in; empty for a built-in one.
 * @return What was found.
 */
inline BrokerLookup lookup_broker(
  const std::string& name, const std::string& adapter, const SpecReader& read_spec = {}
) {
  BrokerLookup found;
  if (const auto* built_in = find_broker(name)) {
    if (!adapter.empty()) {
      found.found_ = BrokerFound::INVALID;
      found.problem_ = name + " is a built-in broker: a broker folder is named for another name only";
      return found;
    }
    found.found_ = BrokerFound::BUILT_IN;
    found.built_in_ = built_in;
    return found;
  }
  if (!user_broker_name(name)) {
    found.problem_ = "no broker " + name;
    return found;
  }
  if (adapter.empty()) {
    found.problem_ = name + " is not a built-in broker, and no broker folder is named for it";
    return found;
  }
  return lookup_folder(name, adapter, read_spec);
}

/**
 * @brief The refusal for a broker that found no usable folder.
 * @param found What was found: `NOT_FOUND`, `INVALID` or `UNSAFE`.
 * @return `adapter.not_found`, `adapter.invalid` or `adapter.unsafe` (exit 1).
 */
inline Reply broker_refusal(const BrokerLookup& found) {
  if (found.refusal_) {
    return *found.refusal_;
  }
  switch (found.found_) {
    case BrokerFound::INVALID:
      return error_reply(Exit::FAILED, "adapter.invalid", found.problem_, "the operator fixes the broker folder");
    case BrokerFound::UNSAFE:
      return error_reply(
        Exit::FAILED, "adapter.unsafe", found.problem_ + "; another user could change the code cmdatl would compile",
        "the operator makes the folder, and each directory on the way to it, theirs and not writable by others "
        "(chmod go-w)"
      );
    default:
      return error_reply(
        Exit::FAILED, "adapter.not_found", found.problem_,
        "the brokers are " + broker_names() +
          "; another is a broker folder named by its path (bars.adapter in a run spec, account.adapter in the "
          "operator's file)"
      );
  }
}

} // namespace auth
} // namespace cmdatl
