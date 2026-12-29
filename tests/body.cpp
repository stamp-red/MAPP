#include "mapp/body.hpp"
#include "mapp/project.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace mapp;
using namespace mapp::har;

int main(int argc, char** argv) {
    if (argc != 2)
        return 1;
    std::ifstream source(argv[1], std::ios::binary);
    auto imported = import_archive(source, [](std::size_t n) {
        auto permission = n == 3   ? Permission::omit
                          : n == 5 ? Permission::truncated
                                   : Permission::approve;
        return Approval{"GET", "delivery-options", permission};
    });
    auto& snapshot = std::get<Snapshot>(imported);
    namespace fs = std::filesystem;
    const auto dir = fs::path(
        "bodies-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir))
        return 1;
    const auto file = dir / "bodies.db";
    Revision key;
    {
        Project project(file);
        key = project.save(snapshot).value();
    }
    const auto saved = Project(file).load(key);
    fs::remove(file);
    fs::remove(dir);
    constexpr std::array labels{"present",     "unavailable", "removed",
                                "unsupported", "truncated",   "present"};
    auto& rows = saved.rows;
    if (rows != snapshot.rows || !saved.skipped.empty() || rows.size() != labels.size())
        return 1;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].ordinal != i + 1 || body_label(rows[i].body) != labels[i] ||
            rows[i].text != (i == 5 ? "express" : ""))
            return 1;
        for (std::size_t j = 0; j < rows.size(); ++j) {
            Outcome expected = Incomplete::missing_input;
            if ((i == 0 || i == 5) && (j == 0 || j == 5))
                expected = i == j ? Decision::agree : Decision::different;
            if (compare_body_text(rows[i], rows[j]) != expected)
                return 1;
        }
    }
    std::cout << "5 body states and 36 ordered comparisons after reopening passed\n";
}
