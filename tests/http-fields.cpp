#include "mapp/har.hpp"
#include "mapp/http_fields.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
using namespace mapp;
using namespace mapp::har;
using enum FieldState;
using Fields = std::vector<Field>;

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void imported() {
    std::istringstream input(R"({"log":{"version":"1.2","entries":[
      {"request":{"method":"GET","headers":[{"name":"X-Option","value":"first"},
        {"name":"X-Ignore","value":"OMIT_UNSELECTED"},{"name":"X-OPTION","value":"second"}]},
        "response":{"status":200},"time":1},
      {"request":{"method":"GET","headers":[{"name":"x-option","value":"first"},
        {"name":"X-Ignore","value":"OMIT_OTHER"},{"name":"x-Option","value":"second"}]},
        "response":{"status":200},"time":2}]}})");
    DetailReview approvals;
    approvals[1].request = {{1, {"X-Option", FieldPermission::keep}},
                            {3, {"X-OPTION", FieldPermission::keep}}};
    approvals[2].request = {{1, {"x-option", FieldPermission::keep}},
                            {3, {"x-Option", FieldPermission::keep}}};
    auto snapshot = std::get<Snapshot>(import_archive(
        input, [](std::size_t) { return Approval{"GET", "delivery"}; }, {}, approvals));
    const auto& a = snapshot.rows.at(0);
    const auto& b = snapshot.rows.at(1);
    auto compare = [&](const Record& other) {
        return compare_fields({a.request_fields, a.response_fields},
                              {other.request_fields, other.response_fields});
    };
    auto result = compare(b);
    check(result.profile == "http-fields-v1" &&
              result.summary.overall == Outcome{Decision::agree} && result.rows.size() == 2,
          "case folding on separately approved names");
    const auto& item = result.rows[1];
    check(item.section == FieldSection::request && item.name == "x-option" &&
              item.occurrence == 2 && item.left == FieldOrigin{3, present} &&
              item.right == FieldOrigin{3, present},
          "second occurrence at source position three");
    auto changed = b;
    auto& fields = changed.request_fields;
    std::swap(fields[0].value, fields[1].value);
    auto reordered = compare(changed);
    check(reordered.summary.overall == Outcome{Decision::different} &&
              reordered.summary.differences == std::vector<std::size_t>{0, 1},
          "ordered duplicates");
    fields[1].state = removed;
    fields[1].value.clear();
    auto gap = compare(changed);
    check(gap.summary.overall == Outcome{Incomplete::missing_input} &&
              gap.summary.differences == std::vector<std::size_t>{0} &&
              gap.rows[1].outcome == Outcome{Incomplete::missing_input} &&
              gap.rows[1].right == FieldOrigin{3, removed},
          "removed evidence takes precedence");
    check(b.request_fields.at(1).value == "second" && item.outcome == Outcome{Decision::agree},
          "immutable observations");
}

void positions() {
    Fields a{{1, "A", present, ""}, {3, "B", present, "left"}, {7, "a", present, "v"}};
    Fields b{{2, "b", present, "left"}, {4, "A", present, ""}, {9, "A", present, "v"}};
    auto pair = [&] { return compare_fields({a, {}}, {b, {}}); };
    auto same = pair();
    check(same.summary.overall == Outcome{Decision::agree} && same.rows.size() == 3 &&
              same.rows[0].right == FieldOrigin{4, present},
          "ignore cross-name order and absolute offset");
    b[1].state = missing;
    auto gap = pair();
    check(gap.summary.overall == Outcome{Incomplete::missing_input} &&
              gap.rows[0].right == FieldOrigin{4, missing} &&
              gap.rows[1].right == FieldOrigin{9, present} &&
              gap.rows[1].outcome == Outcome{Decision::agree},
          "missing placeholder cannot shift later values");
    b[1].state = present;
    b.pop_back();
    auto fewer = pair();
    check(fewer.summary.overall == Outcome{Incomplete::missing_input} &&
              fewer.rows[1].left == FieldOrigin{7, present} && !fewer.rows[1].right,
          "no invented position");
    auto split = compare_fields({a, {}}, {{}, a});
    check(split.summary.overall == Outcome{Incomplete::missing_input} && split.rows.size() == 6 &&
              !split.rows[0].right && !split.rows[3].left &&
              split.rows[3].section == FieldSection::response,
          "request and response stay separate");
    check(compare_fields({}, {}).summary.overall == Outcome{Incomplete::missing_input},
          "empty selection");
    b[1].position = b[0].position;
    auto invalid = pair();
    check(invalid.rows.empty() &&
              invalid.summary.overall == Outcome{InvalidRequest::conflicting_assumptions},
          "duplicate source position");
}

void values() {
    Fields a{{2, "X", present, "a"}, {5, "X", present, "a"}};
    Fields b = a;
    auto pair = [&] { return compare_fields({{}, a}, {{}, b}); };
    check(pair().rows.size() == 2, "identical repeats retained");
    for (auto s : {std::string("A"), std::string("a "), std::string("a\0", 2)}) {
        b[1].value = s;
        check(pair().summary.overall == Outcome{Decision::different}, "exact value bytes");
    }
    a[1] = b[1] = {5, "X", removed, ""};
    check(pair().summary.overall == Outcome{Incomplete::missing_input},
          "two removals cannot agree");
}
} // namespace
int main() {
    imported();
    positions();
    values();
    std::cout << "HTTP fields v1: case, ordered repeats, exact values, omissions and original "
                 "positions passed\n";
}
