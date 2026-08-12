#pragma once

#include <memory>
#include <string>

#include "amr/postgres_repository.hpp"

namespace amr {

struct LibpqConnectionConfig {
  std::string host{"localhost"};
  int port{5432};
  std::string database{"amr_scheduler"};
  std::string user{"amr"};
  std::string password{"amr_password"};
  int connect_timeout_seconds{5};

  std::string to_connection_string() const;
  static LibpqConnectionConfig from_environment();
};

class LibpqSqlExecutor final : public SqlExecutor {
 public:
  explicit LibpqSqlExecutor(std::string connection_string);
  explicit LibpqSqlExecutor(const LibpqConnectionConfig& config);
  ~LibpqSqlExecutor() override;

  LibpqSqlExecutor(const LibpqSqlExecutor&) = delete;
  LibpqSqlExecutor& operator=(const LibpqSqlExecutor&) = delete;

  void run_in_transaction(
      const std::function<void()>& operation) override;
  void execute(const SqlStatement& statement) override;
  std::optional<SqlRow> query_one(const SqlStatement& statement) override;
  std::vector<SqlRow> query(const SqlStatement& statement) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

std::shared_ptr<SqlExecutor> make_libpq_sql_executor(
    const std::string& connection_string);

std::shared_ptr<SqlExecutor> make_libpq_sql_executor(
    const LibpqConnectionConfig& config);

RepositorySet make_libpq_postgres_repositories(
    const LibpqConnectionConfig& config);

}  // namespace amr
