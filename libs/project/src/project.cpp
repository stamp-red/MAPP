#include "mapp/project.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <cmath>
#include <limits>
#include <utility>

namespace mapp {
namespace {
void require(bool ok) {
    if (!ok)
        throw ProjectError{};
}

void execute(sqlite3* db, const char* sql) {
    require(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

struct Transaction {
    sqlite3* db;
    explicit Transaction(sqlite3* handle) : db(handle) {
        execute(db, "BEGIN IMMEDIATE");
    }
    void commit() {
        execute(db, "COMMIT");
        db = nullptr;
    }
    ~Transaction() {
        if (db)
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
};

class Statement {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};

  public:
    Statement(sqlite3* db, const char* sql) {
        sqlite3_stmt* raw = nullptr;
        const int rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
        stmt.reset(raw);
        require(rc == SQLITE_OK);
    }
    void number(int key, std::int64_t value) {
        require(sqlite3_bind_int64(stmt.get(), key, value) == SQLITE_OK);
    }
    void real(int key, double value) {
        require(sqlite3_bind_double(stmt.get(), key, value) == SQLITE_OK);
    }
    void text(int key, const std::string& value) {
        require(value.size() <= (std::numeric_limits<int>::max)());
        require(sqlite3_bind_text(stmt.get(), key, value.data(), static_cast<int>(value.size()),
                                  SQLITE_TRANSIENT) == SQLITE_OK);
    }
    bool next() {
        int rc = sqlite3_step(stmt.get());
        require(rc == SQLITE_ROW || rc == SQLITE_DONE);
        return rc == SQLITE_ROW;
    }
    void write() {
        require(!next());
        require(sqlite3_reset(stmt.get()) == SQLITE_OK);
        require(sqlite3_clear_bindings(stmt.get()) == SQLITE_OK);
    }
    std::int64_t integer(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_INTEGER);
        return sqlite3_column_int64(stmt.get(), col);
    }
    double duration(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_FLOAT);
        return sqlite3_column_double(stmt.get(), col);
    }
    std::string string(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_TEXT);
        auto data = sqlite3_column_text(stmt.get(), col);
        require(data != nullptr);
        return {reinterpret_cast<const char*>(data),
                static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(), col))};
    }
};

std::int64_t scalar(sqlite3* db, const char* sql) {
    Statement query(db, sql);
    require(query.next());
    return query.integer(0);
}

bool migrate(sqlite3* db, Project::Open mode) {
    const auto version = scalar(db, "PRAGMA user_version");
    if (version == 0) {
        require(mode == Project::Open::initialize);
        require(scalar(db, "SELECT count(*) FROM sqlite_master") == 0 &&
                scalar(db, "PRAGMA application_id") == 0);
        execute(db, R"sql(
            PRAGMA application_id=0x4D415050;
            CREATE TABLE project(id TEXT NOT NULL);
            INSERT INTO project VALUES(lower(hex(randomblob(16))));
            CREATE TABLE revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL);
            CREATE TABLE entry(
                rev INTEGER NOT NULL REFERENCES revision, ordinal INTEGER NOT NULL,
                reason INTEGER NOT NULL, method TEXT, route TEXT, status INTEGER,
                duration REAL, media INTEGER, body INTEGER, content TEXT,
                PRIMARY KEY(rev,ordinal)
            );
            PRAGMA user_version=1;
        )sql");
    } else {
        require((version == 1 || version == 2) &&
                scalar(db, "PRAGMA application_id") == 0x4D415050);
    }
    if (version < 2) {
        execute(db, "ALTER TABLE revision ADD COLUMN evicted INTEGER NOT NULL DEFAULT 0;"
                    "PRAGMA user_version=2;");
    }
    return version == 1;
}

template <class T> T tag(std::int64_t value, T last) {
    require(value >= 0 && value <= static_cast<int>(last));
    return static_cast<T>(value);
}
void validate(const har::Record& row) {
    require(row.ordinal > 0 && row.ordinal <= INT64_MAX && !row.method.empty() &&
            !row.route.empty());
    require(row.status >= 100 && row.status <= 599 && std::isfinite(row.duration_ms) &&
            row.duration_ms >= 0);
    tag(static_cast<int>(row.media_type), har::MediaType::application_json);
    tag(static_cast<int>(row.body), har::BodyState::present);
    require(row.body == har::BodyState::present || row.text.empty());
}
} // namespace

struct Project::Storage {
    sqlite3* db = nullptr;
    std::string id;
    ~Storage() {
        if (db)
            sqlite3_close(db);
    }
};

Project::Project(const std::filesystem::path& file, Open mode, std::span<const std::string> active)
    : storage(std::make_unique<Storage>()) {
    const auto name = file.u8string();
    // Only ordinary local filenames. SQLite special names and URIs can select transient storage.
    require(!name.empty() && name != u8":memory:" && !name.starts_with(u8"file:") &&
            name.find(u8'\0') == name.npos);
    auto& db = storage->db;
    require(
        sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &db,
                        SQLITE_OPEN_READWRITE | (mode == Open::initialize ? SQLITE_OPEN_CREATE : 0),
                        nullptr) == SQLITE_OK);
    execute(db, "PRAGMA foreign_keys=ON");
    Transaction tx(db);
    const bool upgraded = migrate(db, mode);
    Statement query(db, "SELECT id FROM project");
    require(query.next());
    storage->id = query.string(0);
    require(id().size() == 32 && !query.next());
    for (const auto& other : active)
        if (id() == other)
            throw ProjectInUse{};
    if (mode == Open::existing || upgraded) {
        // Validate even an empty project before accepting the file.
        Statement entries(
            db, "SELECT rev,ordinal,reason,method,route,status,duration,media,body,content FROM "
                "entry LIMIT 0");
        Statement revisions(db, "SELECT id,policy,evicted FROM revision LIMIT 0");
        if (auto key = latest(); upgraded && key)
            (void)load(*key);
    }
    tx.commit();
}
Project::~Project() = default;
const std::string& Project::id() const noexcept {
    return storage->id;
}

std::optional<Revision> Project::latest() const {
    Statement query(storage->db, "SELECT id FROM revision ORDER BY id DESC LIMIT 1");
    if (!query.next())
        return {};
    return Revision{id(), query.integer(0)};
}

std::optional<Revision> Project::save(const har::Snapshot& snapshot, std::stop_token stop) {
    auto db = storage->db;
    Transaction tx(db);
    require(!snapshot.policy.empty());
    require(std::in_range<std::int64_t>(snapshot.evicted));
    Statement revision(db, "INSERT INTO revision(policy,evicted) VALUES(?,?)");
    revision.text(1, snapshot.policy);
    revision.number(2, static_cast<std::int64_t>(snapshot.evicted));
    revision.write();
    Revision key{id(), sqlite3_last_insert_rowid(db)};
    Statement entry(db, "INSERT INTO entry VALUES(?,?,?,?,?,?,?,?,?,?)");
    std::size_t previous = 0;
    for (const auto& row : snapshot.rows) {
        if (stop.stop_requested())
            return {};
        validate(row);
        require(row.ordinal > previous);
        previous = row.ordinal;
        entry.number(1, key.number);
        entry.number(2, static_cast<std::int64_t>(row.ordinal));
        entry.number(3, -1); // Admitted. Non-negative values are exclusion reasons.
        entry.text(4, row.method);
        entry.text(5, row.route);
        entry.number(6, row.status);
        entry.real(7, row.duration_ms);
        entry.number(8, static_cast<int>(row.media_type));
        entry.number(9, static_cast<int>(row.body));
        entry.text(10, row.text);
        entry.write();
    }
    previous = 0;
    for (auto skipped : snapshot.skipped) {
        if (stop.stop_requested())
            return {};
        require(skipped.ordinal > previous && skipped.ordinal <= INT64_MAX);
        previous = skipped.ordinal;
        tag(static_cast<int>(skipped.reason), har::Reason::excluded);
        entry.number(1, key.number);
        entry.number(2, static_cast<std::int64_t>(skipped.ordinal));
        entry.number(3, static_cast<int>(skipped.reason));
        entry.write();
    }
    if (stop.stop_requested())
        return {};
    tx.commit();
    return key;
}

har::Snapshot Project::load(const Revision& revision) const {
    require(revision.project == id());
    auto db = storage->db;
    Statement policy(db, "SELECT policy,evicted FROM revision WHERE id=?");
    policy.number(1, revision.number);
    require(policy.next());
    har::Snapshot result;
    result.policy = policy.string(0);
    require(std::in_range<std::size_t>(policy.integer(1)));
    result.evicted = static_cast<std::size_t>(policy.integer(1));
    require(!result.policy.empty());
    Statement rows(db, "SELECT ordinal,reason,method,route,status,duration,media,body,content "
                       "FROM entry WHERE rev=? ORDER BY ordinal");
    rows.number(1, revision.number);
    while (rows.next()) {
        require(rows.integer(0) > 0 && std::in_range<std::size_t>(rows.integer(0)));
        const auto ordinal = static_cast<std::size_t>(rows.integer(0));
        if (rows.integer(1) != -1) {
            result.skipped.push_back({ordinal, tag(rows.integer(1), har::Reason::excluded)});
            continue;
        }
        require(std::in_range<int>(rows.integer(4)));
        har::Record row{ordinal,
                        rows.string(2),
                        rows.string(3),
                        static_cast<int>(rows.integer(4)),
                        rows.duration(5),
                        tag(rows.integer(6), har::MediaType::application_json),
                        tag(rows.integer(7), har::BodyState::present),
                        rows.string(8)};
        validate(row);
        result.route_ordinals[row.route].push_back(ordinal);
        result.rows.push_back(std::move(row));
    }
    return result;
}
} // namespace mapp
