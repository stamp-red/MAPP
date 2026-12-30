#include "mapp/project.hpp"
#include "live_codec.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <cmath>
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstring>
#include <limits>
#include <set>
#include <string_view>
#include <vector>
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
    void blob(int key, const std::vector<unsigned char>& value) {
        require(value.size() <= (std::numeric_limits<int>::max)());
        require(sqlite3_bind_blob(stmt.get(), key, value.data(), static_cast<int>(value.size()),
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
    std::vector<unsigned char> bytes(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_BLOB);
        const auto size = sqlite3_column_bytes(stmt.get(), col);
        require(size > 0 && size <= 256 * 1024);
        const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(stmt.get(), col));
        require(data != nullptr);
        return {data, data + size};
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
        require((version == 1 || version == 2 || version == 3) &&
                scalar(db, "PRAGMA application_id") == 0x4D415050);
    }
    if (version < 2) {
        execute(db, "ALTER TABLE revision ADD COLUMN evicted INTEGER NOT NULL DEFAULT 0;"
                    "PRAGMA user_version=2;");
    }
    if (version < 3) {
        execute(db, R"sql(
            CREATE TABLE live_meta(
                id INTEGER PRIMARY KEY CHECK(id=1),
                evicted INTEGER NOT NULL,
                generation INTEGER NOT NULL
            );
            INSERT INTO live_meta VALUES(1,0,0);
            CREATE TABLE live_journal(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                generation INTEGER NOT NULL,
                outcome INTEGER NOT NULL,
                payload BLOB NOT NULL
            );
            CREATE TABLE live_revision(id INTEGER PRIMARY KEY, evicted INTEGER NOT NULL);
            CREATE TABLE live_revision_entry(
                rev INTEGER NOT NULL REFERENCES live_revision(id),
                ordinal INTEGER NOT NULL,
                payload BLOB NOT NULL,
                PRIMARY KEY(rev,ordinal)
            );
            PRAGMA user_version=3;
        )sql");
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

LiveExchange journal_row(sqlite3* db, std::uint64_t id) {
    require(std::in_range<std::int64_t>(id));
    Statement query(db, "SELECT generation,outcome,payload FROM live_journal WHERE id=?");
    query.number(1, static_cast<std::int64_t>(id));
    require(query.next());
    const auto generation = query.integer(0);
    const auto outcome = query.integer(1);
    const auto row = live_detail::decode(query.bytes(2));
    require(!query.next() && row.id == id &&
            std::in_range<std::int64_t>(row.start.generation) &&
            generation == static_cast<std::int64_t>(row.start.generation) &&
            outcome == static_cast<int>(row.outcome));
    return row;
}

bool can_refine(const LiveBody& before, const LiveBody& after) {
    return after.observed_bytes >= before.observed_bytes &&
           (!before.known_total || before.known_total == after.known_total);
}

bool can_refine(const std::optional<LiveRequest>& before,
                const std::optional<LiveRequest>& after) {
    if (!before)
        return true;
    return after && before->method == after->method && before->target == after->target &&
           before->headers == after->headers && can_refine(before->body, after->body);
}

bool can_refine(const std::optional<LiveResponse>& before,
                const std::optional<LiveResponse>& after) {
    if (!before)
        return true;
    return after && before->status == after->status && before->headers == after->headers &&
           can_refine(before->body, after->body);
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

std::uint64_t Project::reserve_live_generation() {
    auto db = storage->db;
    Transaction tx(db);
    const auto previous = scalar(db, "SELECT generation FROM live_meta WHERE id=1");
    require(previous >= 0 && previous < INT64_MAX);
    const auto next = previous + 1;
    Statement update(db, "UPDATE live_meta SET generation=? WHERE id=1 AND generation=?");
    update.number(1, next);
    update.number(2, previous);
    update.write();
    require(sqlite3_changes(db) == 1);
    tx.commit();
    return static_cast<std::uint64_t>(next);
}

LiveAdmission Project::begin_live(LiveExchangeStart request, std::size_t capacity) {
    require(request.project_id == id() && request.generation > 0 &&
            capacity > 0 && capacity <= 10'000);
    auto db = storage->db;
    Transaction tx(db);
    LiveAdmission admission;
    while (scalar(db, "SELECT count(*) FROM live_journal") >=
           static_cast<std::int64_t>(capacity)) {
        std::int64_t oldest_id = 0;
        {
            Statement oldest(db, "SELECT id FROM live_journal WHERE outcome<>0 "
                                 "ORDER BY id LIMIT 1");
            require(oldest.next()); // All in-flight rows exhaust the durable limit.
            oldest_id = oldest.integer(0);
        }
        Statement erase(db, "DELETE FROM live_journal WHERE id=? AND outcome<>0");
        erase.number(1, oldest_id);
        erase.write();
        require(sqlite3_changes(db) == 1);
        admission.evicted_ids.push_back(static_cast<std::uint64_t>(oldest_id));
        execute(db, "UPDATE live_meta SET evicted=evicted+1 WHERE id=1");
        require(sqlite3_changes(db) == 1);
    }

    LiveExchange row;
    row.start = std::move(request);
    const std::vector<unsigned char> placeholder{0};
    Statement insert(db, "INSERT INTO live_journal(generation,outcome,payload) VALUES(?,?,?)");
    require(std::in_range<std::int64_t>(row.start.generation));
    insert.number(1, static_cast<std::int64_t>(row.start.generation));
    insert.number(2, static_cast<int>(LiveOutcome::in_flight));
    insert.blob(3, placeholder);
    insert.write();
    require(sqlite3_last_insert_rowid(db) > 0);
    row.id = static_cast<std::uint64_t>(sqlite3_last_insert_rowid(db));
    live_detail::sanitize(row);
    const auto encoded = live_detail::encode(row);
    Statement update(db, "UPDATE live_journal SET payload=? WHERE id=?");
    update.blob(1, encoded);
    update.number(2, static_cast<std::int64_t>(row.id));
    update.write();
    require(sqlite3_changes(db) == 1);
    const auto evicted = scalar(db, "SELECT evicted FROM live_meta WHERE id=1");
    require(evicted >= 0 && std::in_range<std::size_t>(evicted));
    admission.evicted_total = static_cast<std::size_t>(evicted);
    admission.row = std::move(row);
    tx.commit();
    return admission;
}

LiveExchange Project::update_live(const LiveExchange& exchange) {
    require(exchange.id > 0 && exchange.start.project_id == id());
    auto proposed = exchange;
    live_detail::sanitize(proposed);
    auto db = storage->db;
    Transaction tx(db);
    const auto prior = journal_row(db, proposed.id);
    require(prior.start == proposed.start && prior.outcome == LiveOutcome::in_flight &&
            can_refine(prior.transmitted_request, proposed.transmitted_request) &&
            can_refine(prior.received_response, proposed.received_response) &&
            can_refine(prior.delivered_response, proposed.delivered_response));
    const auto encoded = live_detail::encode(proposed);
    Statement update(db, "UPDATE live_journal SET outcome=?,payload=? WHERE id=? AND outcome=0");
    update.number(1, static_cast<int>(proposed.outcome));
    update.blob(2, encoded);
    update.number(3, static_cast<std::int64_t>(proposed.id));
    update.write();
    require(sqlite3_changes(db) == 1);
    tx.commit();
    return proposed;
}

LiveSnapshot Project::live_journal() const {
    auto db = storage->db;
    LiveSnapshot result;
    const auto count = scalar(db, "SELECT evicted FROM live_meta WHERE id=1");
    require(count >= 0 && std::in_range<std::size_t>(count));
    result.evicted = static_cast<std::size_t>(count);
    Statement rows(db, "SELECT id,generation,outcome,payload FROM live_journal ORDER BY id");
    std::uint64_t previous = 0;
    while (rows.next()) {
        require(result.rows.size() < 10'000 && rows.integer(0) > 0 &&
                static_cast<std::uint64_t>(rows.integer(0)) > previous);
        auto row = live_detail::decode(rows.bytes(3));
        require(row.start.project_id == id() && row.id ==
                static_cast<std::uint64_t>(rows.integer(0)) &&
                std::in_range<std::int64_t>(row.start.generation) &&
                rows.integer(1) == static_cast<std::int64_t>(row.start.generation) &&
                rows.integer(2) == static_cast<int>(row.outcome));
        previous = row.id;
        result.rows.push_back(std::move(row));
    }
    return result;
}

LiveRevision Project::save_live(const LiveSnapshot& snapshot) {
    require(snapshot.rows.size() <= 10'000 &&
            std::in_range<std::int64_t>(snapshot.evicted));
    auto db = storage->db;
    Transaction tx(db);
    // Bound immutable copies made by repeated FREEZE commands.
    require(scalar(db, "SELECT count(*) FROM live_revision") < 64);
    require(live_journal() == snapshot);
    require(scalar(db, "SELECT evicted FROM live_meta WHERE id=1") ==
            static_cast<std::int64_t>(snapshot.evicted));
    Statement revision(db, "INSERT INTO live_revision(evicted) VALUES(?)");
    revision.number(1, static_cast<std::int64_t>(snapshot.evicted));
    revision.write();
    const auto number = sqlite3_last_insert_rowid(db);
    require(number > 0);
    LiveRevision key{id(), number};
    Statement entry(db, "INSERT INTO live_revision_entry(rev,ordinal,payload) VALUES(?,?,?)");
    std::uint64_t previous = 0;
    std::int64_t ordinal = 0;
    for (const auto& row : snapshot.rows) {
        require(row.id > previous && row.outcome != LiveOutcome::in_flight);
        const auto canonical = journal_row(db, row.id);
        require(canonical == row);
        previous = row.id;
        entry.number(1, number);
        entry.number(2, ++ordinal);
        entry.blob(3, live_detail::encode(canonical));
        entry.write();
    }
    tx.commit();
    return key;
}

std::optional<LiveRevision> Project::latest_live() const {
    Statement query(storage->db, "SELECT id FROM live_revision ORDER BY id DESC LIMIT 1");
    if (!query.next())
        return {};
    return LiveRevision{id(), query.integer(0)};
}

LiveSnapshot Project::load_live(const LiveRevision& revision) const {
    require(revision.project == id() && revision.number > 0);
    auto db = storage->db;
    Statement metadata(db, "SELECT evicted FROM live_revision WHERE id=?");
    metadata.number(1, revision.number);
    require(metadata.next());
    const auto evicted = metadata.integer(0);
    require(evicted >= 0 && std::in_range<std::size_t>(evicted) && !metadata.next());
    LiveSnapshot result;
    result.evicted = static_cast<std::size_t>(evicted);
    Statement rows(db, "SELECT ordinal,payload FROM live_revision_entry "
                       "WHERE rev=? ORDER BY ordinal");
    rows.number(1, revision.number);
    std::uint64_t previous = 0;
    while (rows.next()) {
        require(result.rows.size() < 10'000 && rows.integer(0) ==
                static_cast<std::int64_t>(result.rows.size() + 1));
        auto row = live_detail::decode(rows.bytes(1));
        require(row.start.project_id == id() && row.id > previous &&
                row.outcome != LiveOutcome::in_flight);
        previous = row.id;
        result.rows.push_back(std::move(row));
    }
    return result;
}
} // namespace mapp
