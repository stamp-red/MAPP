#include "mapp/accounting.hpp"
#include "mapp/saved_view.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace mapp;

void check(bool value) {
    if (!value)
        throw std::runtime_error("history accounting mismatch");
}

bool selected(const har::Record& row) {
    return row.status == 201;
}

void verify(const har::Snapshot& snapshot) {
    auto filtered = account(snapshot, selected);
    check(filtered == Accounting{100, 4, 0, 6, 90, 15, 75, 55, 20});
    check(explain(filtered) == "total 100 | invalid 4 | oversize 0 | excluded 6 | admitted 90 | "
                               "evicted 15 | retained 75 | hidden 55 | visible 20");
    check(account(snapshot) == Accounting{100, 4, 0, 6, 90, 15, 75, 0, 75});
    check(snapshot.rows.front().ordinal == 26 && snapshot.rows.back().ordinal == 100);
    auto& index = snapshot.route_ordinals.at("delivery-options");
    check(index.size() == 75 && index.front() == 26);
    std::cout << explain(filtered) << '\n' << explain(account(snapshot)) << '\n';
}

int main(int argc, char** argv) {
    if (argc != 2)
        return 1;
    std::ifstream input(argv[1], std::ios::binary);
    auto imported = har::import_archive(input, [](std::size_t n) -> std::optional<har::Approval> {
        if (n <= 10)
            return {};
        return har::Approval{"GET", "delivery-options",
                             n == 30 ? har::Permission::omit : har::Permission::approve};
    });
    const auto& original = std::get<har::Snapshot>(imported);
    auto frozen = freeze_bounded(original, 75);
    verify(frozen);
    check(account(original) == Accounting{100, 4, 0, 6, 90, 0, 90, 0, 90});
    check(account(freeze_bounded(original, 0)) == Accounting{100, 4, 90, 6, 0, 0, 0, 0, 0});
    check(account(freeze_bounded(frozen, 1)) == Accounting{100, 4, 0, 6, 90, 89, 1, 0, 1});
    namespace fs = std::filesystem;
    const auto dir =
        fs::path("accounting-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    auto file = dir / "history.db";
    const auto key = Project(file).save(frozen).value();
    {
        Project reopened(file);
        verify(reopened.load(key));
        const SavedView view(reopened, key);
        auto visible = view.select(selected);
        check(visible.ordinals.size() == 20 && visible.ordinals.front() == 81 &&
              visible.ordinals.back() == 100);
        check(view.select().ordinals.size() == 75);
    }
    fs::remove(file);
    check(fs::remove(dir));
}
