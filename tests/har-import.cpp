#include "mapp/har.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stop_token>
#include <string_view>

namespace {
using namespace mapp::har;

std::string bytes(const char* path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

bool accounting(const char* path) {
    const auto original = bytes(path);
    std::ifstream source(path, std::ios::binary);
    auto result = import_archive(source, [](std::size_t n) -> std::optional<Approval> {
        if (n <= 10) {
            return std::nullopt;
        }
        return Approval{"GET", "delivery-options",
                        n == 30 ? Permission::omit : Permission::approve};
    });
    const auto* snapshot = std::get_if<Snapshot>(&result);
    if (!snapshot || snapshot->rows.size() != 90 || snapshot->skipped.size() != 10 ||
        snapshot->policy != "review-v1" || snapshot->route_ordinals.size() != 1 ||
        original != bytes(path)) {
        return false;
    }
    const auto& index = snapshot->route_ordinals.at("delivery-options");
    if (index.size() != 90 || original.find("OMIT_BODY_30") == original.npos) {
        return false;
    }
    // Compare every stored field, index posting and diagnostic against an allowlist.
    for (std::size_t n = 1; n <= 100; ++n) {
        if (n <= 10) {
            const auto reason = n <= 8 && n % 2 == 0 ? Reason::invalid : Reason::excluded;
            if (snapshot->skipped[n - 1] != Rejection{n, reason}) {
                return false;
            }
        } else {
            const Record expected{n,
                                  "GET",
                                  "delivery-options",
                                  n > 80 ? 201 : 200,
                                  static_cast<double>(1 + (n * 37 + 17) % 997),
                                  MediaType::text_plain,
                                  n == 30 ? BodyState::removed : BodyState::present,
                                  n == 30 ? "" : "choice-" + std::to_string(n)};
            if (snapshot->rows[n - 11] != expected || index[n - 11] != n) {
                return false;
            }
        }
    }
    return true;
}

Result parse(const std::string& data, Limits limits = {}) {
    std::istringstream input(data);
    return import_archive(
        input, [](std::size_t) { return Approval{"GET", "delivery", Permission::approve}; },
        limits);
}

bool boundaries() {
    const std::string row = R"({"time":1.5,"request":{"method":"GET"},"response":{"status":200}})";
    const std::string big = R"({"comment":"OMIT_OVERSIZE",)" + row.substr(1);
    const auto data = R"({"log":{"version":"1.2","entries":[)" + big + "," + row + "]}}";
    const auto snapshot = std::get<Snapshot>(parse(data, {data.size(), 2, row.size()}));
    if (snapshot.skipped != std::vector<Rejection>{{1, Reason::oversize}} ||
        snapshot.rows.size() != 1 || snapshot.rows.front().ordinal != 2 ||
        snapshot.rows.front().duration_ms != 1.5 ||
        std::get<ArchiveError>(parse(data, {data.size() - 1})) != ArchiveError::limit ||
        std::get<ArchiveError>(parse(data, {data.size(), 1})) != ArchiveError::limit) {
        return false;
    }
    std::istringstream unreviewed(data);
    const auto none = std::get<Snapshot>(import_archive(unreviewed));
    return none.rows.empty() && none.route_ordinals.empty() && none.skipped.size() == 2 &&
           std::get<ArchiveError>(parse(data + "!")) == ArchiveError::malformed;
}

bool media_states() {
    const auto data = R"({"log":{"version":"1.2","entries":[
        {"time":1,"request":{"method":"GET"},"response":{"status":200,"content":{"text":"OMIT"}}},
        {"time":1,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"OMIT_TYPE","text":"OMIT"}}},
        {"time":1,"request":{"method":"GET"},"response":{"status":200,"content":{"mimeType":"Application/JSON","text":"[]"}}}
    ]}})";
    auto snapshot = std::get<Snapshot>(parse(data));
    const auto& rows = snapshot.rows;
    return rows.size() == 3 && rows[0].media_type == MediaType::unavailable &&
           rows[1].media_type == MediaType::unsupported && rows[0].text.empty() &&
           rows[1].text.empty() && rows[2].media_type == MediaType::application_json &&
           rows[2].text == "[]";
}

bool syntax() {
    const std::string start = R"({"log":{"version":"1.2","entries":[)";
    const std::string row =
        R"({"time":0,"request":{"method":"G\u0045T"},"response":{"status":200,"content":{"mimeType":"TEXT/PLAIN; x=OMIT","text":"\ud83c\udf31\n"}}})";
    auto ok = std::get<Snapshot>(parse(start + "null," + row + "]}}"));
    if (ok.rows.size() != 1 || ok.rows[0].text != "\xf0\x9f\x8c\xb1\n" ||
        ok.rows[0].media_type != MediaType::text_plain || ok.rows[0].ordinal != 2 ||
        ok.skipped != std::vector<Rejection>{{1, Reason::invalid}}) {
        return false;
    }
    for (auto bad : {"01", "1.", "1e", "false,", R"({"a":1,"\u0061":2})", R"("\ud800")",
                     R"("\udfff")", "\"\xff\"", R"("\z")", "{"}) {
        if (std::get<ArchiveError>(parse(start + bad + "]}}")) != ArchiveError::malformed) {
            return false;
        }
    }
    return std::get<ArchiveError>(parse(start + std::string(35, '['))) == ArchiveError::limit &&
           std::get<ArchiveError>(parse(R"({"log":{"version":"1.1","entries":[]}})")) ==
               ArchiveError::unsupported_version;
}

bool cancellation() {
    const std::string row =
        R"({"time":1,"request":{"method":"GET"},"response":{"status":200,"content":{"text":"synthetic"}}})";
    std::string archive = R"({"log":{"version":"1.2","entries":[)";
    for (int index = 0; index < 128; ++index) {
        if (index != 0)
            archive += ',';
        archive += row;
    }
    archive += "]}}";
    std::stop_source stopped;
    stopped.request_stop();
    std::istringstream untouched(archive);
    const auto early = import_archive(untouched, {}, {}, {}, stopped.get_token());
    if (std::get<ArchiveError>(early) != ArchiveError::cancelled || untouched.tellg() != 0)
        return false;

    std::stop_source during;
    std::istringstream source(archive);
    const auto result = import_archive(
        source,
        [&during](std::size_t ordinal) -> std::optional<Approval> {
            if (ordinal == 1)
                during.request_stop();
            return Approval{"GET", "delivery", Permission::omit};
        },
        {}, {}, during.get_token());
    return std::get<ArchiveError>(result) == ArchiveError::cancelled;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2 || !accounting(argv[1]) || !boundaries() || !media_states() || !syntax() ||
        !cancellation()) {
        std::cerr << "Unexpected archive, projection, rejection or limit result\n";
        return 1;
    }
}
