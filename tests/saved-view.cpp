#include "mapp/saved_view.hpp"

#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace mapp;

void check(bool ok) {
    if (!ok)
        throw std::runtime_error("history view mismatch");
}

int main() {
    using namespace std::chrono;
    namespace fs = std::filesystem;
    const auto dir =
        fs::path("view-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    check(fs::create_directory(dir));
    auto path = dir / "view.db";
    Revision key, other;
    {
        const std::string row =
            R"({"time":1,"request":{"method":"GET"},"response":{"status":200}})";
        std::istringstream input(R"({"log":{"version":"1.2","entries":[)" + row + ",{}," + row +
                                 "," + row + "," + row + "," + row + "]}}");
        auto data =
            har::import_archive(input, [](std::size_t) { return har::Approval{"GET", "example"}; });
        const auto& original = std::get<har::Snapshot>(data);
        check(original.skipped == std::vector<har::Rejection>{{2, har::Reason::invalid}});
        Project project(path);
        key = project.save(original).value();
        other = project.save(original).value();
    }
    const SavedRows source{key, {1, 3, 4, 5, 6}};
    const sys_time<milliseconds> early{seconds{1}}, late{seconds{2}};
    const ViewTimes times{key, {{1, late}, {3, early}, {5, early}}};
    {
        Project project(path);
        const SavedView view(project, key);
        check(view.select() == source);
        check(view.select({}, &times) == SavedRows{key, {3, 5, 1, 4, 6}});
        auto filter = [](const auto& row) { return row.ordinal != 3 && row.ordinal != 6; };
        check(view.select(filter, &times) == SavedRows{key, {5, 1, 4}});
        check(view.select(filter) == SavedRows{key, {1, 4, 5}});
        check(view.select() == source);
        check(SavedView(project, other).select() != source);
        try {
            (void)SavedView(project, other).select({}, &times);
            return 1;
        } catch (const std::invalid_argument&) {
        }
    }
    check(SavedView(Project(path), key).select() == source);
    fs::remove(path);
    check(fs::remove(dir));
    std::cout << "duplicate rows, tied and missing timestamps, filter, restore and reopen passed\n";
}
