#include "mapp/live_history.hpp"
#include "mapp/project.hpp"

#include <chrono>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        mapp::Project project(argv[1], mapp::Project::Open::existing);
        mapp::LiveHistory history(project, project.reserve_live_generation());
        for (int index = 0; index < 2; ++index) {
            mapp::LiveExchangeStart start;
            start.project_id = project.id();
            start.generation = 1;
            start.connection_id = index + 1;
            start.destination = "127.0.0.1:8080";
            start.started_at = std::chrono::sys_time<std::chrono::milliseconds>{
                std::chrono::milliseconds{index == 0 ? 1577836800000LL : 1893456000000LL}};
            start.original_request.method = "GET";
            start.original_request.target = index == 0 ? "/expired-fixture-marker"
                                                       : "/fresh-fixture-marker";
            start.original_request.headers = {
                {"Proxy-Authorization", "Bearer PROXY_FAKE_PRIVATE"},
                {"Authorization", "Bearer APP_FAKE_PRIVATE"},
                {"Cookie", "SESSION_FAKE_PRIVATE"}};
            const auto id = history.start(start);
            history.finish(id, mapp::LiveOutcome::dropped, std::nullopt);
            if (index == 0) (void)history.freeze();
        }
        std::cout << "fictional approved history seeded\n";
        return 0;
    } catch (...) {
        return 1;
    }
}
