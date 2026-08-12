#include "amr/libpq_sql_executor.hpp"

#include <libpq-fe.h>

#include <cstdlib>
#include <exception>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace amr {

namespace {

std::string getenv_or(const char* name, const std::string& fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || std::string(value).empty()) {
    return fallback;
  }
  return value;
}

int getenv_int_or(const char* name, const int fallback) {
  const auto value = getenv_or(name, "");
  if (value.empty()) {
    return fallback;
  }
  return std::stoi(value);
}

std::string quote_conn_value(const std::string& value) {
  std::ostringstream out;
  out << "'";
  for (const char ch : value) {
    if (ch == '\'' || ch == '\\') {
      out << "\\";
    }
    out << ch;
  }
  out << "'";
  return out.str();
}

class ResultHandle {
 public:
  explicit ResultHandle(PGresult* result) : result_(result) {}
  ~ResultHandle() {
    if (result_ != nullptr) {
      PQclear(result_);
    }
  }

  ResultHandle(const ResultHandle&) = delete;
  ResultHandle& operator=(const ResultHandle&) = delete;
  ResultHandle(ResultHandle&& other) noexcept : result_(other.result_) {
    other.result_ = nullptr;
  }
  ResultHandle& operator=(ResultHandle&& other) noexcept {
    if (this != &other) {
      if (result_ != nullptr) {
        PQclear(result_);
      }
      result_ = other.result_;
      other.result_ = nullptr;
    }
    return *this;
  }

  PGresult* get() const {
    return result_;
  }

 private:
  PGresult* result_;
};

std::runtime_error sql_error(const SqlStatement& statement, PGconn* connection,
                             const char* operation) {
  std::ostringstream out;
  out << "SQL " << operation << " failed";
  if (!statement.name.empty()) {
    out << " for " << statement.name;
  }
  out << ": " << PQerrorMessage(connection);
  return std::runtime_error(out.str());
}

void ensure_connection(PGconn* connection, const SqlStatement& statement,
                       const char* operation, const bool allow_reset) {
  if (connection == nullptr) {
    throw std::runtime_error("PostgreSQL connection is null");
  }
  if (PQstatus(connection) == CONNECTION_OK) {
    return;
  }
  if (!allow_reset) {
    throw sql_error(statement, connection, operation);
  }
  PQreset(connection);
  if (PQstatus(connection) != CONNECTION_OK) {
    throw sql_error(statement, connection, operation);
  }
}

ResultHandle exec_params(PGconn* connection, const SqlStatement& statement,
                         const char* operation, const bool allow_reset) {
  ensure_connection(connection, statement, operation, allow_reset);
  std::vector<const char*> values;
  values.reserve(statement.params.size());
  for (const auto& param : statement.params) {
    values.push_back(param.c_str());
  }

  ResultHandle result(PQexecParams(
      connection,
      statement.sql.c_str(),
      static_cast<int>(values.size()),
      nullptr,
      values.empty() ? nullptr : values.data(),
      nullptr,
      nullptr,
      0));

  if (result.get() == nullptr) {
    throw sql_error(statement, connection, operation);
  }

  return result;
}

SqlRow row_from_result(PGresult* result, const int row_index) {
  SqlRow row;
  const int field_count = PQnfields(result);
  for (int field_index = 0; field_index < field_count; ++field_index) {
    const char* name = PQfname(result, field_index);
    if (name == nullptr || PQgetisnull(result, row_index, field_index)) {
      continue;
    }
    row.columns[name] = PQgetvalue(result, row_index, field_index);
  }
  return row;
}

}  // namespace

std::string LibpqConnectionConfig::to_connection_string() const {
  std::ostringstream out;
  out << "host=" << quote_conn_value(host)
      << " port=" << port
      << " dbname=" << quote_conn_value(database)
      << " user=" << quote_conn_value(user)
      << " password=" << quote_conn_value(password)
      << " connect_timeout=" << connect_timeout_seconds;
  return out.str();
}

LibpqConnectionConfig LibpqConnectionConfig::from_environment() {
  LibpqConnectionConfig config;
  config.host = getenv_or("POSTGRES_HOST", config.host);
  config.port = getenv_int_or("POSTGRES_PORT", config.port);
  config.database = getenv_or("POSTGRES_DB", config.database);
  config.user = getenv_or("POSTGRES_USER", config.user);
  config.password = getenv_or("POSTGRES_PASSWORD", config.password);
  config.connect_timeout_seconds =
      getenv_int_or("POSTGRES_CONNECT_TIMEOUT_SECONDS",
                    config.connect_timeout_seconds);
  return config;
}

struct LibpqSqlExecutor::Impl {
  explicit Impl(const std::string& connection_string)
      : connection(PQconnectdb(connection_string.c_str())) {
    if (connection == nullptr) {
      throw std::runtime_error("PQconnectdb returned null");
    }
    if (PQstatus(connection) != CONNECTION_OK) {
      const std::string message = PQerrorMessage(connection);
      PQfinish(connection);
      connection = nullptr;
      throw std::runtime_error("PostgreSQL connection failed: " + message);
    }
  }

  ~Impl() {
    if (connection != nullptr) {
      PQfinish(connection);
    }
  }

  PGconn* connection{};
  bool transaction_active{false};
};

LibpqSqlExecutor::LibpqSqlExecutor(std::string connection_string)
    : impl_(std::make_unique<Impl>(std::move(connection_string))) {}

LibpqSqlExecutor::LibpqSqlExecutor(const LibpqConnectionConfig& config)
    : LibpqSqlExecutor(config.to_connection_string()) {}

LibpqSqlExecutor::~LibpqSqlExecutor() = default;

void LibpqSqlExecutor::run_in_transaction(
    const std::function<void()>& operation) {
  if (impl_->transaction_active) {
    throw std::logic_error("nested PostgreSQL transactions are not supported");
  }

  execute({"transaction.begin", "BEGIN", {}});
  impl_->transaction_active = true;
  try {
    operation();
    execute({"transaction.commit", "COMMIT", {}});
    impl_->transaction_active = false;
  } catch (...) {
    const auto original_error = std::current_exception();
    try {
      execute({"transaction.rollback", "ROLLBACK", {}});
    } catch (...) {
      // Preserve the operation or commit error; rollback is best effort.
    }
    impl_->transaction_active = false;
    std::rethrow_exception(original_error);
  }
}

void LibpqSqlExecutor::execute(const SqlStatement& statement) {
  auto result = exec_params(impl_->connection, statement, "execute",
                            !impl_->transaction_active);
  const auto status = PQresultStatus(result.get());
  if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
    throw sql_error(statement, impl_->connection, "execute");
  }
}

std::optional<SqlRow> LibpqSqlExecutor::query_one(
    const SqlStatement& statement) {
  auto rows = query(statement);
  if (rows.empty()) {
    return std::nullopt;
  }
  return rows.front();
}

std::vector<SqlRow> LibpqSqlExecutor::query(const SqlStatement& statement) {
  auto result = exec_params(impl_->connection, statement, "query",
                            !impl_->transaction_active);
  if (PQresultStatus(result.get()) != PGRES_TUPLES_OK) {
    throw sql_error(statement, impl_->connection, "query");
  }

  std::vector<SqlRow> rows;
  const int row_count = PQntuples(result.get());
  rows.reserve(static_cast<std::size_t>(row_count));
  for (int row_index = 0; row_index < row_count; ++row_index) {
    rows.push_back(row_from_result(result.get(), row_index));
  }
  return rows;
}

std::shared_ptr<SqlExecutor> make_libpq_sql_executor(
    const std::string& connection_string) {
  return std::make_shared<LibpqSqlExecutor>(connection_string);
}

std::shared_ptr<SqlExecutor> make_libpq_sql_executor(
    const LibpqConnectionConfig& config) {
  return std::make_shared<LibpqSqlExecutor>(config);
}

RepositorySet make_libpq_postgres_repositories(
    const LibpqConnectionConfig& config) {
  return make_postgres_repositories(make_libpq_sql_executor(config));
}

}  // namespace amr
