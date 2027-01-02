#include "mapp/project.hpp"
#include "live_codec.hpp"
#include "text_index.hpp"
#include "writer_lease.hpp"

#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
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

bool valid_project_id(std::string_view id) {
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

void execute(sqlite3* db, const char* sql) {
    require(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

struct Transaction {
    sqlite3* db;
    explicit Transaction(sqlite3* handle, bool inspect = false) : db(handle) {
        require(sqlite3_db_readonly(db, "main") == (inspect ? 1 : 0));
        execute(db, inspect ? "BEGIN" : "BEGIN IMMEDIATE");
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
    void blob(int key, std::string_view bytes) {
        require(std::in_range<int>(bytes.size()));
        require(sqlite3_bind_blob(stmt.get(), key, bytes.empty() ? "" : bytes.data(),
                                  static_cast<int>(bytes.size()), SQLITE_TRANSIENT) == SQLITE_OK);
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
    bool is_null(int col) const {
        return sqlite3_column_type(stmt.get(), col) == SQLITE_NULL;
    }
    std::string bytes(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_BLOB);
        const auto count = sqlite3_column_bytes(stmt.get(), col);
        if (count == 0)
            return {};
        auto data = sqlite3_column_blob(stmt.get(), col);
        require(data != nullptr);
        return {static_cast<const char*>(data), static_cast<std::size_t>(count)};
    }
    std::string string(int col) const {
        require(sqlite3_column_type(stmt.get(), col) == SQLITE_TEXT);
        auto data = sqlite3_column_text(stmt.get(), col);
        require(data != nullptr);
        return {reinterpret_cast<const char*>(data),
                static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(), col))};
    }
    std::vector<unsigned char> live_bytes(int col) const {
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
        require(version >= 1 && version <= Project::schema_version && version != 10 &&
                scalar(db, "PRAGMA application_id") == 0x4D415050);
    }
    if (version < 2) {
        execute(db, "ALTER TABLE revision ADD COLUMN evicted INTEGER NOT NULL DEFAULT 0;"
                    "PRAGMA user_version=2;");
    }
    if (version < 3) {
        execute(db, R"sql(
            CREATE TABLE saved_field(
                rev INTEGER NOT NULL, ordinal INTEGER NOT NULL, side INTEGER NOT NULL,
                position INTEGER NOT NULL, name TEXT NOT NULL, state INTEGER NOT NULL, value TEXT NOT NULL,
                PRIMARY KEY(rev,ordinal,side,position),
                FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
            );
            PRAGMA user_version=3;
        )sql");
    }
    if (version < 4) {
        execute(db, "ALTER TABLE entry ADD COLUMN derived INTEGER NOT NULL DEFAULT 0;"
                    "ALTER TABLE entry ADD COLUMN original BLOB;"
                    "PRAGMA user_version=4;");
    }
    if (version < 5) {
        execute(db, R"sql(
            CREATE TABLE saved_timing(
                rev INTEGER NOT NULL, ordinal INTEGER NOT NULL,
                started TEXT, utc_seconds INTEGER, nanos INTEGER,
                blocked REAL, dns REAL, connect_ms REAL, ssl REAL, send_ms REAL, wait_ms REAL, receive REAL,
                PRIMARY KEY(rev,ordinal),
                FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
            );
            PRAGMA user_version=5;
        )sql");
    }
    if (version < 6) {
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
            PRAGMA user_version=6;
        )sql");
    }
    if (version < 7) {
        execute(db, R"sql(
            CREATE TABLE saved_case_id(
                rev INTEGER NOT NULL, ordinal INTEGER NOT NULL,
                value TEXT NOT NULL, field TEXT NOT NULL,
                PRIMARY KEY(rev,ordinal),
                FOREIGN KEY(rev,ordinal) REFERENCES entry(rev,ordinal)
            );
            PRAGMA user_version=7;
        )sql");
    }
    if (version < 8) {
        execute(db, R"sql(
            CREATE TABLE event_revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL);
            CREATE TABLE event_record(
                rev INTEGER NOT NULL REFERENCES event_revision, ordinal INTEGER NOT NULL,
                reason INTEGER NOT NULL, protocol INTEGER, stream TEXT, direction INTEGER,
                observed TEXT, ended TEXT, body INTEGER, content TEXT,
                PRIMARY KEY(rev,ordinal)
            );
            PRAGMA user_version=8;
        )sql");
    }
    if (version < 9) {
        execute(db, R"sql(
            CREATE TABLE comparison_note(
                result INTEGER PRIMARY KEY, rev INTEGER NOT NULL,
                a INTEGER NOT NULL, b INTEGER NOT NULL, profile INTEGER NOT NULL,
                second INTEGER NOT NULL, transposed INTEGER NOT NULL,
                line_a INTEGER NOT NULL, line_b INTEGER NOT NULL,
                name TEXT NOT NULL, author TEXT NOT NULL, tags TEXT NOT NULL,
                note TEXT NOT NULL, bookmarked INTEGER NOT NULL,
                FOREIGN KEY(rev,a) REFERENCES entry(rev,ordinal),
                FOREIGN KEY(rev,b) REFERENCES entry(rev,ordinal)
            );
            PRAGMA user_version=9;
        )sql");
    }
    if (version < 11) {
        bool has_expired = false;
        Statement columns(db, "PRAGMA table_info(live_meta)");
        while (columns.next())
            has_expired |= columns.string(1) == "expired";
        if (!has_expired)
            execute(db, "ALTER TABLE live_meta ADD COLUMN expired INTEGER NOT NULL DEFAULT 0;");
        execute(db, "CREATE TABLE IF NOT EXISTS service_retention("
                    "id INTEGER PRIMARY KEY CHECK(id=1), revision INTEGER NOT NULL,"
                    "history_hours INTEGER NOT NULL, spool_hours INTEGER NOT NULL,"
                    "diagnostic_hours INTEGER NOT NULL, backup_hours INTEGER NOT NULL);"
                    "INSERT OR IGNORE INTO service_retention VALUES(1,1,720,24,168,720);"
                    "PRAGMA user_version=11;");
    }
    if (version < 12) {
        execute(db, R"sql(
            CREATE TABLE live_ws_meta(
                id INTEGER PRIMARY KEY CHECK(id=1), evicted INTEGER NOT NULL
            );
            INSERT INTO live_ws_meta VALUES(1,0);
            CREATE TABLE live_ws_message(
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                generation INTEGER NOT NULL CHECK(generation>0),
                connection_id INTEGER NOT NULL CHECK(connection_id>0),
                exchange_id INTEGER NOT NULL REFERENCES live_journal(id) ON DELETE CASCADE,
                ordinal INTEGER NOT NULL CHECK(ordinal>0),
                direction INTEGER NOT NULL CHECK(direction IN (0,1)),
                text INTEGER NOT NULL CHECK(text IN (0,1)),
                original_size INTEGER NOT NULL CHECK(original_size>=0),
                transmitted_size INTEGER NOT NULL DEFAULT 0 CHECK(transmitted_size>=0),
                original_availability INTEGER NOT NULL CHECK(original_availability IN (1,2,3)),
                transmitted_availability INTEGER NOT NULL DEFAULT 0
                    CHECK(transmitted_availability IN (0,1,2,3)),
                original_content BLOB NOT NULL,
                transmitted_content BLOB NOT NULL DEFAULT X'',
                outcome INTEGER NOT NULL DEFAULT 0 CHECK(outcome BETWEEN 0 AND 4),
                started_at_ms INTEGER NOT NULL CHECK(started_at_ms>=0),
                duration_ms REAL,
                UNIQUE(exchange_id,ordinal)
            );
            PRAGMA user_version=12;
        )sql");
    }
    if (version < 13) {
        execute(db, R"sql(
            CREATE TABLE proxy_rule_meta(
                id INTEGER PRIMARY KEY CHECK(id=1),
                revision INTEGER NOT NULL CHECK(revision>0),
                cursor INTEGER NOT NULL CHECK(cursor>0)
            );
            INSERT INTO proxy_rule_meta VALUES(1,1,1);
            CREATE TABLE proxy_rule_snapshot(
                id INTEGER PRIMARY KEY CHECK(id>0),
                encoded BLOB NOT NULL CHECK(length(encoded)<=32768)
            );
            INSERT INTO proxy_rule_snapshot VALUES(1,X'');
            PRAGMA user_version=13;
        )sql");
    }
    if (version < 14) {
        execute(db, R"sql(
            CREATE TABLE replay_intent(
                command_id TEXT PRIMARY KEY CHECK(length(command_id)=32),
                source_id INTEGER NOT NULL CHECK(source_id>0),
                exchange_id INTEGER CHECK(exchange_id>0)
            );
            PRAGMA user_version=14;
        )sql");
    }
    return version > 0 && version < Project::schema_version;
}

template <class T> T tag(std::int64_t value, T last) {
    require(value >= 0 && value <= static_cast<int>(last));
    return static_cast<T>(value);
}
constexpr auto note_select =
    "SELECT result,rev,a,b,profile,second,transposed,line_a,line_b,name,author,tags,note,"
    "bookmarked FROM comparison_note";

void validate_note(sqlite3* db, const ComparisonNote& note) {
    const auto& s = note.selection;
    require(static_cast<std::int64_t>(s.profile) >= 0);
    // Unknown versions are opaque on read. Keep their notes accessible without
    // interpreting the selection or permitting the writer to create such a result.
    const auto problem = check_profile(s.pin(), Representation::text, Representation::text);
    if (problem)
        require(note.result > 0);
    else
        require(s.profile == SavedProfile::lines_v1 || (!s.second && !s.line_a && !s.line_b));
    require(std::in_range<std::int64_t>(s.line_a) && std::in_range<std::int64_t>(s.line_b));
    auto bounded = [](const std::string& value, std::size_t limit) {
        return value.size() <= limit && value.find('\0') == value.npos;
    };
    require(bounded(note.name, 160) && bounded(note.author, 128) && bounded(note.tags, 512) &&
            bounded(note.note, 8192) && note.name.find_first_not_of(" \t\r\n") != note.name.npos &&
            note.author.find_first_not_of(" \t\r\n") != note.author.npos);
    require(note.source.number > 0);
    for (auto ordinal : {note.a, note.b}) {
        require(ordinal > 0 && std::in_range<std::int64_t>(ordinal));
        Statement source(db, "SELECT reason,body FROM entry WHERE rev=? AND ordinal=?");
        source.number(1, note.source.number);
        source.number(2, static_cast<std::int64_t>(ordinal));
        require(source.next() && source.integer(0) == -1 &&
                source.integer(1) == static_cast<int>(har::BodyState::present));
    }
}

void validate_field(const har::Field& field) {
    require(field.position > 0 && std::in_range<std::int64_t>(field.position) &&
            !field.name.empty());
    tag(static_cast<int>(field.state), har::FieldState::present);
    require(field.state == har::FieldState::present ? har::may_save_field_value(field.name)
                                                    : field.value.empty());
}

void save_fields(Statement& insert, std::int64_t revision, std::size_t ordinal, int side,
                 const std::vector<har::Field>& fields) {
    std::size_t previous = 0;
    for (const auto& field : fields) {
        validate_field(field);
        require(field.position > previous);
        previous = field.position;
        insert.number(1, revision);
        insert.number(2, static_cast<std::int64_t>(ordinal));
        insert.number(3, side);
        insert.number(4, static_cast<std::int64_t>(field.position));
        insert.text(5, field.name);
        insert.number(6, static_cast<int>(field.state));
        insert.text(7, field.value);
        insert.write();
    }
}

har::Record& saved_row(har::Snapshot& snapshot, std::int64_t source) {
    require(std::in_range<std::size_t>(source));
    const auto ordinal = static_cast<std::size_t>(source);
    auto it = std::ranges::lower_bound(snapshot.rows, ordinal, {}, &har::Record::ordinal);
    require(it != snapshot.rows.end() && it->ordinal == ordinal);
    return *it;
}

void save_timing(Statement& insert, std::int64_t revision, const har::Record& row) {
    if (!row.timing)
        return;
    insert.number(1, revision);
    insert.number(2, static_cast<std::int64_t>(row.ordinal));
    if (const auto& start = row.timing->start) {
        require(har::parse_start_time(start->source) == start);
        insert.text(3, start->source);
        insert.number(4, start->utc.unix_seconds);
        insert.number(5, start->utc.nanoseconds);
    }
    int column = 6;
    for (auto ms : row.timing->phases_ms) {
        if (ms) {
            require(std::isfinite(*ms) && *ms >= 0);
            insert.real(column, *ms);
        }
        ++column;
    }
    insert.write();
}

constexpr auto timing_select =
    "SELECT ordinal,started,utc_seconds,nanos,blocked,dns,connect_ms,ssl,"
    "send_ms,wait_ms,receive FROM saved_timing WHERE rev=? ORDER BY ordinal";

void load_timings(sqlite3* db, std::int64_t revision, har::Snapshot& snapshot) {
    Statement query(db, timing_select);
    query.number(1, revision);
    while (query.next()) {
        auto& row = saved_row(snapshot, query.integer(0));
        require(!row.timing);
        auto& timing = row.timing.emplace();
        if (query.is_null(1)) {
            require(query.is_null(2) && query.is_null(3));
        } else {
            timing.start = har::parse_start_time(query.string(1));
            require(timing.start && timing.start->utc.unix_seconds == query.integer(2) &&
                    timing.start->utc.nanoseconds == query.integer(3));
        }
        int column = 4;
        for (auto& ms : timing.phases_ms) {
            if (!query.is_null(column)) {
                ms = query.duration(column);
                require(std::isfinite(*ms) && *ms >= 0);
            }
            ++column;
        }
    }
}

constexpr auto case_select =
    "SELECT ordinal,value,field FROM saved_case_id WHERE rev=? ORDER BY ordinal";

constexpr auto event_select =
    "SELECT ordinal,reason,protocol,stream,direction,observed,ended,body,content "
    "FROM event_record WHERE rev=? ORDER BY ordinal";

void load_case_ids(sqlite3* db, std::int64_t revision, har::Snapshot& snapshot) {
    Statement query(db, case_select);
    query.number(1, revision);
    while (query.next()) {
        auto& row = saved_row(snapshot, query.integer(0));
        require(!row.case_id);
        row.case_id = har::CaseId{query.string(1), query.string(2), snapshot.policy};
        require(row.case_id->valid());
    }
}

void load_fields(sqlite3* db, std::int64_t revision, har::Snapshot& snapshot) {
    Statement query(db, "SELECT ordinal,side,position,name,state,value FROM saved_field "
                        "WHERE rev=? ORDER BY ordinal,side,position");
    query.number(1, revision);
    while (query.next()) {
        require(std::in_range<std::size_t>(query.integer(2)));
        auto& row = saved_row(snapshot, query.integer(0));
        const auto side = query.integer(1);
        require(side == 0 || side == 1);
        auto& fields = side == 0 ? row.request_fields : row.response_fields;
        har::Field field{static_cast<std::size_t>(query.integer(2)), query.string(3),
                         tag(query.integer(4), har::FieldState::present), query.string(5)};
        validate_field(field);
        require(fields.empty() || fields.back().position < field.position);
        fields.push_back(std::move(field));
    }
}

void validate(const har::Record& row) {
    require(row.ordinal > 0 && row.ordinal <= INT64_MAX && !row.method.empty() &&
            !row.route.empty());
    require(row.status >= 100 && row.status <= 599 && std::isfinite(row.duration_ms) &&
            row.duration_ms >= 0);
    tag(static_cast<int>(row.media_type), har::MediaType::application_json);
    tag(static_cast<int>(row.body), har::BodyState::present);
    require(row.body == har::BodyState::present || row.text.empty());
    require(std::holds_alternative<std::monostate>(row.evidence) ||
            row.representation() != har::BodyRepresentation::unavailable);
}

LiveExchange journal_row(sqlite3* db, std::uint64_t id) {
    require(std::in_range<std::int64_t>(id));
    Statement query(db, "SELECT generation,outcome,payload FROM live_journal WHERE id=?");
    query.number(1, static_cast<std::int64_t>(id));
    require(query.next());
    const auto generation = query.integer(0);
    const auto outcome = query.integer(1);
    const auto row = live_detail::decode(query.live_bytes(2));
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

bool can_refine(const LiveRequest& before, const LiveRequest& after) {
    return before.method == after.method && before.target == after.target &&
           before.headers == after.headers && can_refine(before.body, after.body);
}

bool can_refine(const std::optional<LiveRequest>& before,
                const std::optional<LiveRequest>& after) {
    if (!before)
        return true;
    return after && can_refine(*before, *after);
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
    // Keep ownership through sqlite3_close, including on constructor failure.
    detail::WriterLease writer;
    sqlite3* db = nullptr;
    bool fresh = false;
    std::string id;
    project_detail::TextIndex text_index;
    ~Storage() {
        if (db)
            sqlite3_close(db);
    }
};

Project::Project(const std::filesystem::path& file, Open mode,
                 std::span<const std::string> active, std::string_view initialize_id)
    : storage(std::make_unique<Storage>()) {
    const auto name = file.u8string();
    // Only ordinary local filenames. SQLite special names and URIs can select transient storage.
    require(!name.empty() && name != u8":memory:" && !name.starts_with(u8"file:") &&
            name.find(u8'\0') == name.npos);
    require(initialize_id.empty() ||
            (mode == Open::initialize && valid_project_id(initialize_id) &&
             initialize_id != "00000000000000000000000000000000"));
    auto& db = storage->db;
    const bool inspect = mode == Open::read_only;
    const int flags = inspect ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE;
    require(sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &db,
                            flags | (mode == Open::initialize ? SQLITE_OPEN_CREATE : 0),
                            nullptr) == SQLITE_OK);
    if (!inspect)
        storage->writer.acquire(file);
    // Let a short read finish while committing, or a commit finish while refreshing.
    // The session lease itself remains nonblocking.
    require(sqlite3_busy_timeout(db, 1000) == SQLITE_OK);
    execute(db, "PRAGMA foreign_keys=ON");
    if (!inspect) {
        execute(db, "PRAGMA secure_delete=ON");
        require(scalar(db, "PRAGMA secure_delete") == 1);
    }
    Transaction tx(db, inspect);
    storage->fresh = mode == Open::initialize && scalar(db, "PRAGMA user_version") == 0;
    require(initialize_id.empty() || storage->fresh);
    if (inspect)
        require(scalar(db, "PRAGMA user_version") == schema_version &&
                scalar(db, "PRAGMA application_id") == 0x4D415050);
    const bool upgraded = !inspect && migrate(db, mode);
    if (!initialize_id.empty()) {
        Statement set_id(db, "UPDATE project SET id=?");
        set_id.text(1, std::string(initialize_id));
        set_id.write();
    }
    Statement query(db, "SELECT id FROM project");
    require(query.next());
    storage->id = query.string(0);
    require(valid_project_id(id()) && !query.next());
    for (const auto& other : active)
        if (id() == other)
            throw ProjectInUse{};
    if (mode != Open::initialize || upgraded) {
        // Validate even an empty project before accepting the file.
        Statement entries(db, "SELECT "
                              "rev,ordinal,reason,method,route,status,duration,media,body,content,"
                              "derived,original FROM "
                              "entry LIMIT 0");
        Statement revisions(db, "SELECT id,policy,evicted FROM revision LIMIT 0");
        Statement times(db, timing_select);
        Statement cases(db, case_select);
        Statement event_revisions(db, "SELECT id,policy FROM event_revision LIMIT 0");
        Statement events(db, event_select);
        Statement notebook(db, note_select);
        Statement fields(
            db, "SELECT rev,ordinal,side,position,name,state,value FROM saved_field LIMIT 0");
        Statement live_metadata(db, "SELECT id,evicted,generation,expired FROM live_meta");
        require(live_metadata.next() && live_metadata.integer(0) == 1 &&
                live_metadata.integer(1) >= 0 && live_metadata.integer(2) >= 0 &&
                live_metadata.integer(3) >= 0 &&
                !live_metadata.next());
        (void)service_retention();
        Statement live_journal_columns(
            db, "SELECT id,generation,outcome,payload FROM live_journal LIMIT 0");
        Statement live_revision_columns(db, "SELECT id,evicted FROM live_revision LIMIT 0");
        Statement live_entry_columns(
            db, "SELECT rev,ordinal,payload FROM live_revision_entry LIMIT 0");
        Statement ws_metadata(db, "SELECT id,evicted FROM live_ws_meta");
        require(ws_metadata.next() && ws_metadata.integer(0) == 1 &&
                ws_metadata.integer(1) >= 0 && !ws_metadata.next());
        Statement ws_columns(db, "SELECT id,generation,connection_id,exchange_id,ordinal,"
                                 "direction,text,original_size,transmitted_size,"
                                 "original_availability,transmitted_availability,"
                                 "original_content,transmitted_content,outcome,started_at_ms,"
                                 "duration_ms FROM live_ws_message LIMIT 0");
        (void)proxy_rules();
        Statement replay_columns(db, "SELECT command_id,source_id,exchange_id "
                                     "FROM replay_intent LIMIT 0");
        require(scalar(db, "SELECT count(*) FROM replay_intent") <= 10000);
        if (auto key = latest(); upgraded && key)
            (void)load(*key);
    }
    tx.commit();
}
Project::~Project() = default;

std::string Project::read_existing_id(const std::filesystem::path& file) {
    const auto name = file.u8string();
    require(!name.empty() && name != u8":memory:" && !name.starts_with(u8"file:") &&
            name.find(u8'\0') == name.npos);

    sqlite3* raw = nullptr;
    const int opened = sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &raw,
                                       SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    require(opened == SQLITE_OK && db != nullptr);
    const auto version = scalar(db.get(), "PRAGMA user_version");
    require(version >= 1 && version <= schema_version && version != 10 &&
            scalar(db.get(), "PRAGMA application_id") == 0x4D415050);
    Statement query(db.get(), "SELECT id FROM project");
    require(query.next());
    auto id = query.string(0);
    require(valid_project_id(id) && !query.next());
    return id;
}

const std::string& Project::id() const noexcept {
    return storage->id;
}

bool Project::read_only() const noexcept {
    return sqlite3_db_readonly(storage->db, "main") == 1;
}

ProxyRuleState Project::proxy_rules() const {
    Statement meta(storage->db, "SELECT revision,cursor FROM proxy_rule_meta WHERE id=1");
    require(meta.next());
    const auto revision = meta.integer(0);
    const auto cursor = meta.integer(1);
    require(revision > 0 && cursor > 0 && !meta.next());
    Statement bounds(storage->db,
                     "SELECT min(id),max(id),count(*) FROM proxy_rule_snapshot");
    require(bounds.next() && !bounds.is_null(0) && !bounds.is_null(1));
    const auto first = bounds.integer(0), last = bounds.integer(1), count = bounds.integer(2);
    require(first > 0 && last >= first && count >= 1 && count <= 64 &&
            last - first == count - 1 && cursor >= first && cursor <= last && !bounds.next());
    Statement snapshot(storage->db, "SELECT encoded FROM proxy_rule_snapshot WHERE id=?");
    snapshot.number(1, cursor);
    require(snapshot.next());
    auto encoded = snapshot.bytes(0);
    require(encoded.size() <= 32768 && !snapshot.next());
    return {static_cast<std::uint64_t>(revision), std::move(encoded),
            cursor > first, cursor < last};
}

bool Project::set_proxy_rules(ProxyRuleState& state, std::string encoded) {
    require(!read_only() && state.revision > 0 && state.revision < INT64_MAX &&
            encoded.size() <= 32768);
    Transaction tx(storage->db);
    const auto current = proxy_rules();
    if (current.revision != state.revision)
        return false;
    Statement cursor(storage->db, "SELECT cursor FROM proxy_rule_meta WHERE id=1");
    require(cursor.next());
    const auto position = cursor.integer(0);
    require(position < INT64_MAX);
    Statement erase(storage->db, "DELETE FROM proxy_rule_snapshot WHERE id>?");
    erase.number(1, position);
    erase.write();
    Statement insert(storage->db, "INSERT INTO proxy_rule_snapshot(id,encoded) VALUES(?,?)");
    insert.number(1, position + 1);
    insert.blob(2, encoded);
    insert.write();
    // Keep at most 64 bounded snapshots (2 MiB). Undo is available only for
    // retained adjacent revisions; no unbounded project growth from edits.
    if (position >= 64) {
        Statement prune(storage->db, "DELETE FROM proxy_rule_snapshot WHERE id<=?");
        prune.number(1, position - 63);
        prune.write();
    }
    Statement update(storage->db, "UPDATE proxy_rule_meta SET revision=revision+1,cursor=? "
                                  "WHERE id=1 AND revision=?");
    update.number(1, position + 1);
    update.number(2, static_cast<std::int64_t>(state.revision));
    update.write();
    require(sqlite3_changes(storage->db) == 1);
    tx.commit();
    state = proxy_rules();
    return true;
}

bool Project::undo_proxy_rules(ProxyRuleState& state) {
    require(!read_only() && state.revision > 0 && state.revision < INT64_MAX);
    Transaction tx(storage->db);
    const auto current = proxy_rules();
    if (current.revision != state.revision || !current.can_undo)
        return false;
    Statement cursor(storage->db, "SELECT cursor FROM proxy_rule_meta WHERE id=1");
    require(cursor.next());
    Statement update(storage->db, "UPDATE proxy_rule_meta SET revision=revision+1,cursor=? "
                                  "WHERE id=1 AND revision=?");
    update.number(1, cursor.integer(0) - 1);
    update.number(2, static_cast<std::int64_t>(state.revision));
    update.write();
    require(sqlite3_changes(storage->db) == 1);
    tx.commit();
    state = proxy_rules();
    return true;
}

bool Project::redo_proxy_rules(ProxyRuleState& state) {
    require(!read_only() && state.revision > 0 && state.revision < INT64_MAX);
    Transaction tx(storage->db);
    const auto current = proxy_rules();
    if (current.revision != state.revision || !current.can_redo)
        return false;
    Statement cursor(storage->db, "SELECT cursor FROM proxy_rule_meta WHERE id=1");
    require(cursor.next());
    Statement update(storage->db, "UPDATE proxy_rule_meta SET revision=revision+1,cursor=? "
                                  "WHERE id=1 AND revision=?");
    update.number(1, cursor.integer(0) + 1);
    update.number(2, static_cast<std::int64_t>(state.revision));
    update.write();
    require(sqlite3_changes(storage->db) == 1);
    tx.commit();
    state = proxy_rules();
    return true;
}

bool Project::can_remove(const std::filesystem::path& file) const {
    if (read_only() || !storage->writer.owns(file))
        return false;
    // A neighbouring filename alone does not establish ownership. Let SQLite finish
    // any recovery before proceeding, never unlink a journal or WAL by hand.
    for (auto suffix : {"-journal", "-wal", "-shm"}) {
        auto side = file;
        side += suffix;
        std::error_code error;
        if (std::filesystem::symlink_status(side, error).type() !=
            std::filesystem::file_type::not_found)
            return false;
    }
    try {
        return read_existing_id(file) == id() && storage->writer.owns(file);
    } catch (const ProjectError&) {
        return false;
    }
}

bool Project::remove_local(std::unique_ptr<Project> writer, const std::filesystem::path& file) {
    if (!writer || !writer->can_remove(file))
        return false;
    auto& db = writer->storage->db;
    if (sqlite3_close(db) != SQLITE_OK)
        return false;
    db = nullptr;
    return writer->storage->writer.remove(file);
}

std::variant<har::ArchiveError, EventRevision> Project::import_events(std::istream& source,
                                                                      const events::Review& review,
                                                                      har::Limits limits,
                                                                      std::stop_token stop) {
    auto parsed = events::import_transcript(source, review, limits, stop);
    if (const auto* error = std::get_if<har::ArchiveError>(&parsed))
        return *error;

    auto db = storage->db;
    Transaction tx(db);
    execute(db, "INSERT INTO event_revision(policy) VALUES('review-events-v1')");
    EventRevision key{id(), sqlite3_last_insert_rowid(db)};
    Statement insert(db, "INSERT INTO event_record(rev,ordinal,reason,protocol,stream,direction,"
                         "observed,ended,body,content) VALUES(?,?,?,?,?,?,?,?,?,?)");
    for (const auto& record : std::get<events::Transcript>(parsed).records) {
        if (stop.stop_requested())
            return har::ArchiveError::cancelled;
        insert.number(1, key.number);
        if (const auto* skip = std::get_if<har::Rejection>(&record)) {
            insert.number(2, static_cast<std::int64_t>(skip->ordinal));
            insert.number(3, static_cast<int>(skip->reason));
        } else {
            const auto& event = std::get<events::Event>(record);
            insert.number(2, static_cast<std::int64_t>(event.ordinal));
            insert.number(3, -1);
            insert.number(4, static_cast<int>(event.stream.protocol));
            insert.text(5, event.stream.label);
            insert.number(6, static_cast<int>(event.direction));
            if (event.at)
                insert.text(7, event.at->source);
            if (event.end)
                insert.text(8, event.end->source);
            insert.number(9, static_cast<int>(event.data));
            if (event.data == har::BodyState::present)
                insert.text(10, event.text);
        }
        insert.write();
    }
    if (stop.stop_requested())
        return har::ArchiveError::cancelled;
    tx.commit();
    return key;
}

std::optional<EventRevision> Project::latest_events() const {
    Statement query(storage->db, "SELECT id FROM event_revision ORDER BY id DESC LIMIT 1");
    if (!query.next())
        return {};
    return EventRevision{id(), query.integer(0)};
}

std::vector<EventRevision> Project::event_revisions() const {
    Statement query(storage->db, "SELECT id FROM event_revision ORDER BY id");
    std::vector<EventRevision> result;
    while (query.next())
        result.push_back({id(), query.integer(0)});
    return result;
}

events::Transcript Project::load_events(const EventRevision& revision) const {
    require(revision.project == id());
    auto db = storage->db;
    Statement policy(db, "SELECT policy FROM event_revision WHERE id=?");
    policy.number(1, revision.number);
    require(policy.next() && policy.string(0) == "review-events-v1");

    events::Transcript result;
    Statement rows(db, event_select);
    rows.number(1, revision.number);
    auto time = [&](int column) -> std::optional<har::StartTime> {
        if (rows.is_null(column))
            return {};
        auto parsed = har::parse_start_time(rows.string(column));
        require(parsed.has_value());
        return parsed;
    };
    while (rows.next()) {
        const auto ordinal = result.records.size() + 1;
        require(std::cmp_equal(rows.integer(0), ordinal));
        if (rows.integer(1) != -1) {
            for (int col = 2; col <= 8; ++col)
                require(rows.is_null(col));
            result.records.emplace_back(
                har::Rejection{ordinal, tag(rows.integer(1), har::Reason::excluded)});
            continue;
        }
        events::Stream stream{tag(rows.integer(2), events::Protocol::sse), rows.string(3)};
        const auto direction = tag(rows.integer(4), events::Direction::received);
        const auto state = tag(rows.integer(7), har::BodyState::present);
        require(har::valid_label(stream.label) && (stream.protocol != events::Protocol::sse ||
                                                   direction == events::Direction::received));
        require(rows.is_null(8) == (state != har::BodyState::present));
        events::Event event{ordinal, std::move(stream), direction, time(5), time(6), state, {}};
        require(!event.at || !event.end || event.at->utc <= event.end->utc);
        if (state == har::BodyState::present)
            event.text = rows.string(8);
        result.records.emplace_back(std::move(event));
    }
    return result;
}

std::optional<Revision> Project::latest() const {
    Statement query(storage->db, "SELECT id FROM revision ORDER BY id DESC LIMIT 1");
    if (!query.next())
        return {};
    return Revision{id(), query.integer(0)};
}

std::vector<Revision> Project::revisions() const {
    Statement query(storage->db, "SELECT id FROM revision ORDER BY id");
    std::vector<Revision> result;
    while (query.next())
        result.push_back({id(), query.integer(0)});
    return result;
}

std::optional<Revision> Project::save(const har::Snapshot& snapshot, std::stop_token stop) {
    Transaction tx(storage->db);
    auto key = insert_snapshot(snapshot, stop, 0);
    if (key)
        tx.commit();
    return key;
}

std::optional<Revision> Project::insert_snapshot(const har::Snapshot& snapshot,
                                                 std::stop_token stop, std::int64_t number) {
    auto db = storage->db;
    require(!snapshot.policy.empty());
    require(std::in_range<std::int64_t>(snapshot.evicted));
    Statement revision(db, "INSERT INTO revision(policy,evicted,id) VALUES(?,?,nullif(?,0))");
    revision.text(1, snapshot.policy);
    revision.number(2, static_cast<std::int64_t>(snapshot.evicted));
    revision.number(3, number);
    revision.write();
    Revision key{id(), sqlite3_last_insert_rowid(db)};
    Statement entry(db, "INSERT INTO entry(rev,ordinal,reason,method,route,status,duration,"
                        "media,body,content,derived,original) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    Statement field(db, "INSERT INTO saved_field VALUES(?,?,?,?,?,?,?)");
    Statement timing(db, "INSERT INTO saved_timing VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    Statement cases(db, "INSERT INTO saved_case_id(rev,ordinal,value,field) VALUES(?,?,?,?)");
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
        entry.number(11, std::holds_alternative<har::DerivedDisplay>(row.evidence));
        if (auto bytes = row.original_bytes())
            entry.blob(12, *bytes);
        entry.write();
        save_fields(field, key.number, row.ordinal, 0, row.request_fields);
        save_fields(field, key.number, row.ordinal, 1, row.response_fields);
        save_timing(timing, key.number, row);
        if (const auto& id = row.case_id) {
            require(id->valid() && id->policy == snapshot.policy);
            cases.number(1, key.number);
            cases.number(2, static_cast<std::int64_t>(row.ordinal));
            cases.text(3, id->value);
            cases.text(4, id->field);
            cases.write();
        }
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
        entry.number(11, 0);
        entry.write();
    }
    if (stop.stop_requested())
        return {};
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
    Statement rows(
        db,
        "SELECT ordinal,reason,method,route,status,duration,media,body,content,derived,original "
        "FROM entry WHERE rev=? ORDER BY ordinal");
    rows.number(1, revision.number);
    while (rows.next()) {
        require(rows.integer(0) > 0 && std::in_range<std::size_t>(rows.integer(0)));
        const auto ordinal = static_cast<std::size_t>(rows.integer(0));
        if (rows.integer(1) != -1) {
            require(rows.integer(9) == 0 && rows.is_null(10));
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
        const auto derived = rows.integer(9);
        require(derived == 0 || derived == 1);
        if (derived) {
            require(rows.is_null(10));
            row.evidence = har::DerivedDisplay{};
        } else if (!rows.is_null(10)) {
            row.evidence = har::PreservedBytes{rows.bytes(10)};
        }
        validate(row);
        result.route_ordinals[row.route].push_back(ordinal);
        result.rows.push_back(std::move(row));
    }
    load_fields(db, revision.number, result);
    load_timings(db, revision.number, result);
    load_case_ids(db, revision.number, result);
    return result;
}

std::int64_t Project::save_note(const ComparisonNote& note) {
    require(note.source.project == id() && note.result == 0);
    Transaction tx(storage->db);
    const auto result = insert_note(note);
    tx.commit();
    return result;
}

std::int64_t Project::insert_note(const ComparisonNote& note) {
    auto db = storage->db;
    validate_note(db, note);
    Statement entry(db, "INSERT INTO comparison_note(rev,a,b,profile,second,transposed,line_a,"
                        "line_b,name,author,tags,note,bookmarked,result) "
                        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,nullif(?,0))");
    entry.number(1, note.source.number);
    entry.number(2, static_cast<std::int64_t>(note.a));
    entry.number(3, static_cast<std::int64_t>(note.b));
    entry.number(4, static_cast<std::int64_t>(note.selection.profile));
    entry.number(5, note.selection.second);
    entry.number(6, note.selection.transposed);
    entry.number(7, static_cast<std::int64_t>(note.selection.line_a));
    entry.number(8, static_cast<std::int64_t>(note.selection.line_b));
    entry.text(9, note.name);
    entry.text(10, note.author);
    entry.text(11, note.tags);
    entry.text(12, note.note);
    entry.number(13, note.bookmarked);
    entry.number(14, note.result);
    entry.write();
    const auto result = sqlite3_last_insert_rowid(db);
    require(result > 0);
    return result;
}

namespace {
ComparisonNote read_note(sqlite3* db, const std::string& project, Statement& rows) {
    auto ordinal = [&](int column) {
        const auto value = rows.integer(column);
        require(std::in_range<std::size_t>(value));
        return static_cast<std::size_t>(value);
    };
    auto flag = [&](int column) {
        const auto value = rows.integer(column);
        require(value == 0 || value == 1);
        return value == 1;
    };
    ComparisonNote note{
        {project, rows.integer(1)},
        ordinal(2),
        ordinal(3),
        {static_cast<SavedProfile>(rows.integer(4)), flag(5), flag(6), ordinal(7), ordinal(8)},
        rows.string(9),
        rows.string(10),
        rows.string(11),
        rows.string(12),
        flag(13),
        rows.integer(0)};
    require(note.result > 0);
    validate_note(db, note);
    return note;
}
} // namespace

std::vector<ComparisonNote> Project::notes() const {
    auto db = storage->db;
    const auto sql = std::string(note_select) + " ORDER BY result DESC";
    Statement rows(db, sql.c_str());
    std::vector<ComparisonNote> result;
    while (rows.next())
        result.push_back(read_note(db, id(), rows));
    return result;
}

RevisionBackup Project::backup(const Revision& revision) const {
    require(revision.number > 0);
    RevisionBackup result;
    result.source = revision;
    result.snapshot = load(revision);
    // Both tables are append-only. A single statement freezes this revision's
    // notes, even for an inspecting window while the writer appends a result.
    const auto sql = std::string(note_select) + " WHERE rev=? ORDER BY result";
    Statement rows(storage->db, sql.c_str());
    rows.number(1, revision.number);
    while (rows.next())
        result.notes.push_back(read_note(storage->db, id(), rows));
    return result;
}

namespace {
void require_no_other_history(sqlite3* db) {
    require(scalar(db, "SELECT count(*) FROM event_revision") == 0 &&
            scalar(db, "SELECT count(*) FROM live_revision") == 0 &&
            scalar(db, "SELECT count(*) FROM live_journal") == 0 &&
            scalar(db, "SELECT count(*) FROM live_ws_message") == 0 &&
            scalar(db, "SELECT count(*) FROM replay_intent") == 0 &&
            scalar(db, "SELECT evicted FROM live_ws_meta") == 0 &&
            scalar(db, "SELECT generation FROM live_meta") == 0 &&
            scalar(db, "SELECT evicted FROM live_meta") == 0);
}
} // namespace

RevisionBackup Project::read_backup() const {
    auto db = storage->db;
    Transaction tx(db, true);
    require(valid_project_id(id()) && scalar(db, "SELECT count(*) FROM revision") == 1);
    require_no_other_history(db);
    Statement pages(db, "PRAGMA quick_check");
    require(pages.next() && pages.string(0) == "ok" && !pages.next());
    Statement refs(db, "PRAGMA foreign_key_check");
    require(!refs.next());
    const auto key = latest();
    require(key.has_value());
    auto data = backup(*key);
    require(scalar(db, "SELECT count(*) FROM comparison_note") ==
            static_cast<std::int64_t>(data.results()));
    tx.commit();
    return data;
}

void Project::restore_backup(const RevisionBackup& data) {
    auto db = storage->db;
    Transaction tx(db);
    require(storage->fresh && id() != data.source.project && !latest());
    require_no_other_history(db);
    const auto key = insert_snapshot(data.snapshot, {}, data.number());
    require(key && key->number == data.number());
    for (const auto& note : data.notes)
        require(note.source == data.source && insert_note(note) == note.result);
    tx.commit();
}

ComparisonNote Project::note(std::int64_t result) const {
    auto db = storage->db;
    const auto sql = std::string(note_select) + " WHERE result=?";
    Statement entry(db, sql.c_str());
    entry.number(1, result);
    require(entry.next());
    auto saved = read_note(db, id(), entry);
    require(!entry.next());
    return saved;
}

namespace {
TextSources collect_sources(sqlite3* db, const std::string& project, std::int64_t revision,
                            std::int64_t result) {
    TextSources sources;
    Statement ids(db, "SELECT 0,id FROM revision WHERE id>? UNION ALL "
                      "SELECT 1,result FROM comparison_note WHERE result>? ORDER BY 1,2");
    ids.number(1, revision);
    ids.number(2, result);
    while (ids.next()) {
        if (ids.integer(0) == 0)
            sources.revisions.push_back({project, ids.integer(1)});
        else
            sources.results.push_back(ids.integer(1));
    }
    return sources;
}
} // namespace

TextSources Project::text_sources() const {
    return collect_sources(storage->db, id(), 0, 0);
}

void Project::refresh_text_index() const {
    auto& index = storage->text_index;
    try {
        const auto sources = collect_sources(storage->db, id(), index.revision, index.result);
        for (const auto& source : sources.revisions)
            index.add(source, load(source));
        for (auto number : sources.results)
            index.add(note(number));
    } catch (...) {
        // A failed append can leave incomplete postings. Retry from scratch.
        index = {};
        throw;
    }
}

std::vector<TextHit> Project::find_text(std::string_view literal) const {
    if (literal.empty())
        return {};
    refresh_text_index();
    return storage->text_index.find(literal);
}

void Project::rebuild_text_index() const {
    storage->text_index = {};
    refresh_text_index();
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

std::optional<Project::ReplayIntentReceipt> Project::replay_intent(
    std::string_view command_id) const {
    if (command_id.size() != 32 ||
        !std::all_of(command_id.begin(), command_id.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) return std::nullopt;
    Statement prior(storage->db, "SELECT source_id,exchange_id FROM replay_intent "
                                 "WHERE command_id=?");
    prior.text(1, std::string(command_id));
    if (!prior.next()) return std::nullopt;
    const auto source = prior.integer(0);
    const auto linked = prior.is_null(1) ? 0 : prior.integer(1);
    require(source > 0 && linked >= 0 && !prior.next());
    return ReplayIntentReceipt{static_cast<std::uint64_t>(source),
                               static_cast<std::uint64_t>(linked)};
}

Project::ReplayIntentResult Project::reserve_replay_intent(
    std::string_view command_id, std::uint64_t source_id) {
    const auto lower_hex = [](std::string_view value, std::size_t size) {
        return value.size() == size &&
            std::all_of(value.begin(), value.end(), [](unsigned char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            });
    };
    if (!lower_hex(command_id, 32) ||
        source_id == 0 || !std::in_range<std::int64_t>(source_id))
        return {ReplayIntentState::conflict, 0};
    auto db = storage->db;
    Transaction tx(db);
    Statement prior(db, "SELECT source_id,exchange_id FROM replay_intent "
                        "WHERE command_id=?");
    prior.text(1, std::string(command_id));
    if (prior.next()) {
        if (prior.integer(0) != static_cast<std::int64_t>(source_id))
            return {ReplayIntentState::conflict, 0};
        const auto linked = prior.is_null(1) ? 0 : prior.integer(1);
        return {linked > 0 ? ReplayIntentState::linked : ReplayIntentState::outcome_unknown,
                static_cast<std::uint64_t>(linked)};
    }
    if (scalar(db, "SELECT count(*) FROM replay_intent") >= 10000)
        return {ReplayIntentState::conflict, 0};
    Statement source(db, "SELECT outcome FROM live_journal WHERE id=?");
    source.number(1, static_cast<std::int64_t>(source_id));
    if (!source.next() || source.integer(0) == static_cast<int>(LiveOutcome::in_flight))
        return {ReplayIntentState::source_unavailable, 0};
    Statement insert(db, "INSERT INTO replay_intent(command_id,source_id) VALUES(?,?)");
    insert.text(1, std::string(command_id));
    insert.number(2, static_cast<std::int64_t>(source_id));
    insert.write();
    tx.commit();
    return {ReplayIntentState::reserved, 0};
}

LiveAdmission Project::begin_live(LiveExchangeStart request, std::size_t capacity) {
    require(request.project_id == id() && request.generation > 0 &&
            capacity > 0 && capacity <= 10'000);
    auto db = storage->db;
    Transaction tx(db);
    if (request.replay_of) {
        require(std::in_range<std::int64_t>(request.replay_of));
        Statement intent(db, "SELECT source_id,exchange_id FROM replay_intent "
                             "WHERE command_id=?");
        intent.text(1, request.replay_command_id);
        require(intent.next() && intent.integer(0) ==
                    static_cast<std::int64_t>(request.replay_of) && intent.is_null(1));
        Statement source(db, "SELECT outcome FROM live_journal WHERE id=?");
        source.number(1, static_cast<std::int64_t>(request.replay_of));
        require(source.next() && source.integer(0) != static_cast<int>(LiveOutcome::in_flight));
    }
    LiveAdmission admission;
    while (scalar(db, "SELECT count(*) FROM live_journal") >=
           static_cast<std::int64_t>(capacity)) {
        std::int64_t oldest_id = 0;
        {
            Statement oldest(db, "SELECT id FROM live_journal WHERE outcome<>0 "
                                 "AND id<>? ORDER BY id LIMIT 1");
            oldest.number(1, static_cast<std::int64_t>(request.replay_of));
            require(oldest.next()); // All in-flight rows exhaust the durable limit.
            oldest_id = oldest.integer(0);
        }
        Statement ws_count(db, "SELECT count(*) FROM live_ws_message WHERE exchange_id=?");
        ws_count.number(1, oldest_id);
        require(ws_count.next());
        const auto ws_evicted = ws_count.integer(0);
        require(ws_evicted >= 0 && ws_evicted <= 512);
        if (ws_evicted > 0) {
            Statement ws_meta(db, "UPDATE live_ws_meta SET evicted=evicted+? WHERE id=1");
            ws_meta.number(1, ws_evicted);
            ws_meta.write();
            require(sqlite3_changes(db) == 1);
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
    if (row.start.replay_of) {
        Statement link(db, "UPDATE replay_intent SET exchange_id=? WHERE command_id=? "
                           "AND source_id=? AND exchange_id IS NULL");
        link.number(1, static_cast<std::int64_t>(row.id));
        link.text(2, row.start.replay_command_id);
        link.number(3, static_cast<std::int64_t>(row.start.replay_of));
        link.write();
        require(sqlite3_changes(db) == 1);
    }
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
    auto prior_start = prior.start;
    prior_start.original_request.body = proposed.start.original_request.body;
    const bool negotiated_hop =
        prior.start.protocol == "HTTP/2" &&
        prior.start.origin_protocol == LiveHopProtocol::unknown &&
        prior.start.client_stream_id > 0 &&
        proposed.start.origin_protocol != LiveHopProtocol::unknown &&
        !prior.transmitted_request && !prior.received_response &&
        !prior.delivered_response && !proposed.transmitted_request &&
        !proposed.received_response && !proposed.delivered_response;
    if (negotiated_hop) {
        prior_start.origin_protocol = proposed.start.origin_protocol;
        prior_start.origin_stream_id = proposed.start.origin_stream_id;
        prior_start.normalization = proposed.start.normalization;
    }
    require(prior_start == proposed.start &&
            can_refine(prior.start.original_request, proposed.start.original_request) &&
            prior.outcome == LiveOutcome::in_flight &&
            (!prior.response_capture_excluded || proposed.response_capture_excluded) &&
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
        auto row = live_detail::decode(rows.live_bytes(3));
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

namespace {
constexpr std::size_t max_ws_retained_content = 64 * 1024;
constexpr std::uint64_t max_ws_message_bytes = 1024 * 1024;

void validate_ws_content(std::uint64_t size, LiveWsAvailability availability,
                         const std::string& content, bool may_be_absent) {
    require(size <= max_ws_message_bytes && content.size() <= max_ws_retained_content);
    switch (availability) {
    case LiveWsAvailability::none:
        require(may_be_absent && size == 0 && content.empty());
        break;
    case LiveWsAvailability::retained:
        require(content.size() == size);
        break;
    case LiveWsAvailability::omitted_by_policy:
        require(content.empty());
        break;
    case LiveWsAvailability::truncated_by_limit:
        // A service may configure a smaller per-direction retention limit.
        // The durable row records only the retained prefix, not that setting.
        require(size > content.size() && !content.empty());
        break;
    }
}

void validate_ws_message(const LiveWsMessage& message, std::string_view project) {
    require(message.project_id == project && message.generation > 0 &&
            message.connection_id > 0 && message.exchange_id > 0 && message.ordinal > 0 &&
            message.started_at.time_since_epoch().count() >= 0 &&
            std::in_range<std::int64_t>(message.generation) &&
            std::in_range<std::int64_t>(message.connection_id) &&
            std::in_range<std::int64_t>(message.exchange_id) &&
            std::in_range<std::int64_t>(message.ordinal) &&
            std::in_range<std::int64_t>(message.original_size) &&
            std::in_range<std::int64_t>(message.transmitted_size));
    validate_ws_content(message.original_size, message.original_availability,
                        message.original_content, false);
    validate_ws_content(message.transmitted_size, message.transmitted_availability,
                        message.transmitted_content, true);
    if (message.outcome == LiveWsOutcome::in_flight)
        require(message.transmitted_availability == LiveWsAvailability::none &&
                !message.duration_ms);
    else if (message.outcome == LiveWsOutcome::forwarded)
        require(message.transmitted_availability != LiveWsAvailability::none);
    else
        require(message.transmitted_size == 0 &&
                message.transmitted_availability == LiveWsAvailability::none &&
                message.transmitted_content.empty());
    if (message.duration_ms)
        require(std::isfinite(*message.duration_ms) && *message.duration_ms >= 0);
}

constexpr auto ws_select =
    "SELECT id,generation,connection_id,exchange_id,ordinal,direction,text,"
    "original_size,transmitted_size,original_availability,transmitted_availability,"
    "original_content,transmitted_content,outcome,started_at_ms,duration_ms "
    "FROM live_ws_message";

LiveWsMessage read_ws_message(Statement& row, std::string_view project) {
    LiveWsMessage message;
    require(row.integer(0) > 0 && row.integer(1) > 0 && row.integer(2) > 0 &&
            row.integer(3) > 0 && row.integer(4) > 0 && row.integer(7) >= 0 &&
            row.integer(8) >= 0 && row.integer(14) >= 0);
    message.id = static_cast<std::uint64_t>(row.integer(0));
    message.project_id = project;
    message.generation = static_cast<std::uint64_t>(row.integer(1));
    message.connection_id = static_cast<std::uint64_t>(row.integer(2));
    message.exchange_id = static_cast<std::uint64_t>(row.integer(3));
    message.ordinal = static_cast<std::uint64_t>(row.integer(4));
    message.direction = tag(row.integer(5), LiveWsDirection::origin_to_client);
    require(row.integer(6) == 0 || row.integer(6) == 1);
    message.text = row.integer(6) == 1;
    message.original_size = static_cast<std::uint64_t>(row.integer(7));
    message.transmitted_size = static_cast<std::uint64_t>(row.integer(8));
    message.original_availability =
        tag(row.integer(9), LiveWsAvailability::truncated_by_limit);
    message.transmitted_availability =
        tag(row.integer(10), LiveWsAvailability::truncated_by_limit);
    message.original_content = row.bytes(11);
    message.transmitted_content = row.bytes(12);
    message.outcome = tag(row.integer(13), LiveWsOutcome::incomplete);
    message.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
        std::chrono::milliseconds{row.integer(14)}};
    if (!row.is_null(15)) message.duration_ms = row.duration(15);
    validate_ws_message(message, project);
    return message;
}
} // namespace

LiveWsMessage Project::begin_live_ws(LiveWsMessage message, std::size_t capacity) {
    validate_ws_message(message, id());
    require(message.id == 0 && message.outcome == LiveWsOutcome::in_flight &&
            capacity > 0 && capacity <= 512);
    auto db = storage->db;
    Transaction tx(db);
    const auto parent = journal_row(db, message.exchange_id);
    require(parent.outcome == LiveOutcome::in_flight &&
            parent.start.project_id == id() &&
            parent.start.generation == message.generation &&
            parent.start.connection_id == message.connection_id &&
            parent.start.protocol == "HTTP/1.1" &&
            parent.received_response && parent.received_response->status == 101 &&
            parent.delivered_response && parent.delivered_response->status == 101);
    while (scalar(db, "SELECT count(*) FROM live_ws_message") >=
           static_cast<std::int64_t>(capacity)) {
        std::int64_t oldest_id = 0;
        {
            Statement oldest(db, "SELECT id FROM live_ws_message WHERE outcome<>0 "
                                 "ORDER BY id LIMIT 1");
            require(oldest.next());
            oldest_id = oldest.integer(0);
        }
        Statement erase(db, "DELETE FROM live_ws_message WHERE id=? AND outcome<>0");
        erase.number(1, oldest_id);
        erase.write();
        require(sqlite3_changes(db) == 1);
        execute(db, "UPDATE live_ws_meta SET evicted=evicted+1 WHERE id=1");
    }
    Statement insert(db, "INSERT INTO live_ws_message("
                         "generation,connection_id,exchange_id,ordinal,direction,text,"
                         "original_size,original_availability,original_content,started_at_ms) "
                         "VALUES(?,?,?,?,?,?,?,?,?,?)");
    insert.number(1, static_cast<std::int64_t>(message.generation));
    insert.number(2, static_cast<std::int64_t>(message.connection_id));
    insert.number(3, static_cast<std::int64_t>(message.exchange_id));
    insert.number(4, static_cast<std::int64_t>(message.ordinal));
    insert.number(5, static_cast<int>(message.direction));
    insert.number(6, message.text ? 1 : 0);
    insert.number(7, static_cast<std::int64_t>(message.original_size));
    insert.number(8, static_cast<int>(message.original_availability));
    insert.blob(9, message.original_content);
    insert.number(10, message.started_at.time_since_epoch().count());
    insert.write();
    require(sqlite3_last_insert_rowid(db) > 0);
    message.id = static_cast<std::uint64_t>(sqlite3_last_insert_rowid(db));
    tx.commit();
    return message;
}

LiveWsMessage Project::update_live_ws(const LiveWsMessage& message) {
    validate_ws_message(message, id());
    require(message.id > 0 && message.outcome != LiveWsOutcome::in_flight);
    auto db = storage->db;
    Transaction tx(db);
    const auto sql = std::string(ws_select) + " WHERE id=?";
    Statement prior_row(db, sql.c_str());
    prior_row.number(1, static_cast<std::int64_t>(message.id));
    require(prior_row.next());
    const auto prior = read_ws_message(prior_row, id());
    require(!prior_row.next() && prior.outcome == LiveWsOutcome::in_flight &&
            prior.id == message.id && prior.project_id == message.project_id &&
            prior.generation == message.generation &&
            prior.connection_id == message.connection_id &&
            prior.exchange_id == message.exchange_id && prior.ordinal == message.ordinal &&
            prior.direction == message.direction && prior.text == message.text &&
            prior.original_size == message.original_size &&
            prior.original_availability == message.original_availability &&
            prior.original_content == message.original_content &&
            prior.started_at == message.started_at);
    Statement update(db, "UPDATE live_ws_message SET transmitted_size=?,"
                         "transmitted_availability=?,transmitted_content=?,outcome=?,"
                         "duration_ms=? WHERE id=? AND outcome=0");
    update.number(1, static_cast<std::int64_t>(message.transmitted_size));
    update.number(2, static_cast<int>(message.transmitted_availability));
    update.blob(3, message.transmitted_content);
    update.number(4, static_cast<int>(message.outcome));
    if (message.duration_ms) update.real(5, *message.duration_ms);
    update.number(6, static_cast<std::int64_t>(message.id));
    update.write();
    require(sqlite3_changes(db) == 1);
    tx.commit();
    return message;
}

LiveWsSnapshot Project::live_ws_journal() const {
    auto db = storage->db;
    LiveWsSnapshot result;
    const auto evicted = scalar(db, "SELECT evicted FROM live_ws_meta WHERE id=1");
    require(evicted >= 0 && std::in_range<std::size_t>(evicted));
    result.evicted = static_cast<std::size_t>(evicted);
    const auto ordered_sql = std::string(ws_select) + " ORDER BY id";
    Statement rows(db, ordered_sql.c_str());
    std::uint64_t previous = 0;
    while (rows.next()) {
        require(result.messages.size() < 512);
        auto message = read_ws_message(rows, id());
        require(message.id > previous);
        previous = message.id;
        result.messages.push_back(std::move(message));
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
        auto row = live_detail::decode(rows.live_bytes(1));
        require(row.start.project_id == id() && row.id > previous &&
                row.outcome != LiveOutcome::in_flight);
        previous = row.id;
        result.rows.push_back(std::move(row));
    }
    return result;
}

namespace {
Project::LiveExpiryPlan live_expiry_plan(sqlite3* db, std::string_view project,
                                         std::int64_t cutoff_ms) {
    require(cutoff_ms >= 0);
    Project::LiveExpiryPlan plan;
    plan.cutoff_ms = cutoff_ms;
    const auto expired = scalar(db, "SELECT expired FROM live_meta WHERE id=1");
    require(expired >= 0);
    plan.previously_expired = static_cast<std::uint64_t>(expired);
    Statement journal(db, "SELECT id,outcome,payload FROM live_journal ORDER BY id");
    std::size_t inspected = 0;
    while (journal.next()) {
        require(++inspected <= 10'000);
        const auto id = journal.integer(0);
        const auto row = live_detail::decode(journal.live_bytes(2));
        require(id > 0 && row.id == static_cast<std::uint64_t>(id) &&
                row.start.project_id == project &&
                journal.integer(1) == static_cast<int>(row.outcome));
        if (row.outcome != LiveOutcome::in_flight &&
            row.start.started_at.time_since_epoch().count() < cutoff_ms)
            plan.journal_ids.push_back(row.id);
    }
    Statement revisions(db, "SELECT id FROM live_revision ORDER BY id");
    std::size_t frozen_inspected = 0;
    while (revisions.next()) {
        const auto revision = revisions.integer(0);
        require(revision > 0 && plan.frozen_revisions.size() < 64);
        Statement rows(db, "SELECT ordinal,payload FROM live_revision_entry "
                           "WHERE rev=? ORDER BY ordinal");
        rows.number(1, revision);
        std::size_t count = 0, eligible = 0;
        while (rows.next()) {
            require(++frozen_inspected <= 100'000 && ++count <= 10'000 &&
                    rows.integer(0) == static_cast<std::int64_t>(count));
            const auto row = live_detail::decode(rows.live_bytes(1));
            require(row.start.project_id == project && row.outcome != LiveOutcome::in_flight);
            if (row.start.started_at.time_since_epoch().count() < cutoff_ms)
                ++eligible;
        }
        // Frozen revisions are immutable approved snapshots. Never erase a
        // still-in-window row as collateral of an older row's expiry.
        if (count != 0 && eligible == count) {
            plan.frozen_revisions.push_back(revision);
            plan.frozen_rows += count;
            plan.collateral_rows += count - eligible;
        } else if (eligible != 0) {
            plan.held_expired_rows += eligible;
        }
    }
    return plan;
}
} // namespace

Project::LiveExpiryPlan Project::preview_live_expiry(std::int64_t cutoff_ms) const {
    auto db = storage->db;
    Transaction tx(db, read_only());
    const auto plan = live_expiry_plan(db, id(), cutoff_ms);
    tx.commit();
    return plan;
}

bool Project::purge_live_expiry(const LiveExpiryPlan& reviewed) {
    require(!read_only());
    auto db = storage->db;
    Transaction tx(db);
    const auto current = live_expiry_plan(db, id(), reviewed.cutoff_ms);
    if (current != reviewed)
        return false;
    Statement remove_entries(db, "DELETE FROM live_revision_entry WHERE rev=?");
    Statement remove_revision(db, "DELETE FROM live_revision WHERE id=?");
    for (const auto revision : reviewed.frozen_revisions) {
        remove_entries.number(1, revision);
        remove_entries.write();
        remove_revision.number(1, revision);
        remove_revision.write();
        require(sqlite3_changes(db) == 1);
    }
    Statement remove_journal(db, "DELETE FROM live_journal WHERE id=? AND outcome<>0");
    for (const auto id : reviewed.journal_ids) {
        require(std::in_range<std::int64_t>(id));
        remove_journal.number(1, static_cast<std::int64_t>(id));
        remove_journal.write();
        require(sqlite3_changes(db) == 1);
    }
    require(reviewed.journal_ids.size() <= static_cast<std::size_t>(INT64_MAX) &&
            reviewed.previously_expired <= static_cast<std::uint64_t>(INT64_MAX) -
                                                reviewed.journal_ids.size());
    Statement count(db, "UPDATE live_meta SET expired=expired+? WHERE id=1");
    count.number(1, static_cast<std::int64_t>(reviewed.journal_ids.size()));
    count.write();
    require(sqlite3_changes(db) == 1);
    tx.commit();
    return true;
}

Project::ServiceRetentionPolicy Project::service_retention() const {
    Statement query(storage->db, "SELECT revision,history_hours,spool_hours,diagnostic_hours,"
                                 "backup_hours FROM service_retention WHERE id=1");
    require(query.next());
    const auto revision = query.integer(0);
    const auto history = query.integer(1);
    const auto spool = query.integer(2);
    const auto diagnostic = query.integer(3);
    const auto backup = query.integer(4);
    require(revision > 0 && history >= 1 && history <= 2160 && spool >= 1 && spool <= 72 &&
            diagnostic >= 1 && diagnostic <= 720 && backup >= 1 && backup <= 2160 &&
            !query.next());
    return {static_cast<std::uint64_t>(revision), static_cast<std::uint32_t>(history),
            static_cast<std::uint32_t>(spool), static_cast<std::uint32_t>(diagnostic),
            static_cast<std::uint32_t>(backup)};
}

bool Project::set_service_retention(ServiceRetentionPolicy& policy) {
    require(!read_only() && policy.revision > 0 && policy.revision < INT64_MAX &&
            policy.history_hours >= 1 && policy.history_hours <= 2160 &&
            policy.spool_hours >= 1 && policy.spool_hours <= 72 &&
            policy.diagnostic_hours >= 1 && policy.diagnostic_hours <= 720 &&
            policy.backup_hours >= 1 && policy.backup_hours <= 2160);
    Transaction tx(storage->db);
    Statement update(storage->db, "UPDATE service_retention SET revision=revision+1,"
                                  "history_hours=?,spool_hours=?,diagnostic_hours=?,"
                                  "backup_hours=? WHERE id=1 AND revision=?");
    update.number(1, policy.history_hours);
    update.number(2, policy.spool_hours);
    update.number(3, policy.diagnostic_hours);
    update.number(4, policy.backup_hours);
    update.number(5, static_cast<std::int64_t>(policy.revision));
    update.write();
    if (sqlite3_changes(storage->db) != 1)
        return false;
    tx.commit();
    ++policy.revision;
    return true;
}

bool Project::backup_service_owned(const std::filesystem::path& destination) const {
    const auto name = destination.u8string();
    require(!name.empty() && name != u8":memory:" && !name.starts_with(u8"file:") &&
            name.find(u8'\0') == name.npos);
    sqlite3* raw = nullptr;
    if (sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &raw,
                        SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (raw) (void)sqlite3_close(raw);
        return false;
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> target(raw, sqlite3_close);
    sqlite3_backup* backup = sqlite3_backup_init(target.get(), "main", storage->db, "main");
    if (!backup) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    int step = SQLITE_OK;
    while (step == SQLITE_OK && std::chrono::steady_clock::now() < deadline)
        step = sqlite3_backup_step(backup, 128);
    const int finished = sqlite3_backup_finish(backup);
    return step == SQLITE_DONE && finished == SQLITE_OK;
}
} // namespace mapp
