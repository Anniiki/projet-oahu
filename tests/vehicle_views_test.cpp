#include "tdur/game/vehicle_views.hpp"
#include <iostream>

using namespace tdur::game;

int main(int argc, char** argv) {
    std::vector<std::byte> bytes(40 + 636);
    auto put = [&](size_t k, uint32_t v) {
        for (int i = 0; i < 4; i++)
            bytes[k + i] = std::byte((v >> (i * 8)) & 255);
    };
    put(4, 8);
    put(8, 2);
    put(12, 16);
    put(16, 9997);
    put(20, 12);
    put(28, 236);
    put(32, 1);
    put(44 + 4, std::bit_cast<uint32_t>(1.f));
    put(44 + 184, 100013);
    put(44 + 188, 236);
    put(44 + 192, 23);
    put(44 + 404, std::bit_cast<uint32_t>(.3f));
    put(44 + 428, std::bit_cast<uint32_t>(1.f));
    auto table = VehicleViews::parse(bytes);
    if (!table || table->size() != 1 || table->find(9997, 23) ||
        table->find(236, 24))
        return 1;
    for (size_t n = 0; n < bytes.size(); ++n)
        if (VehicleViews::parse(std::span(bytes).first(n)))
            return 2;
    const auto original = bytes;
    for (size_t k : {4, 8, 12, 16, 20, 24, 32, 36, 40, 48, 228, 232, 448}) {
        put(k, 0xffffffff);
        if (VehicleViews::parse(bytes))
            return 3;
        bytes = original;
    }
    put(28, 9997);
    if (VehicleViews::parse(bytes))
        return 12;
    bytes = original;
    put(44 + 420, std::bit_cast<uint32_t>(.3f));
    put(44 + 424, std::bit_cast<uint32_t>(1.f));
    put(44 + 428, 0);
    if (VehicleViews::parse(bytes))
        return 13;
    MountedViews mode;
    mode.select(*table, 236, 1);
    if (mode.cycle(ChaseView::near_chase) || !mode.cycle(ChaseView::bumper) ||
        !mode.selected())
        return 4;
    const std::array<float, 16> pose{1, 0, 0, 0, 0,  1,  0,  0,
                                     0, 0, 1, 0, 10, 20, 30, 1};
    const auto front = mode.transform(pose);
    mode.input.look_horizontal = -1;
    if (mode.transform(pose).target[0] >= front.eye[0])
        return 10;
    mode.input.look_horizontal = 0;
    mode.input.rear_view = true;
    const auto back = mode.transform(pose);
    if (std::abs(front.eye[0] - 10.3) > 1e-6 || front.target[2] != 31 ||
        back.target[2] != 29 || mode.cycle(ChaseView::bumper))
        return 5;
    mode.select(*table, 236, -1);
    mode.input = {};
    if (!mode.cycle(ChaseView::bumper) || mode.transform(pose).target[2] != 29)
        return 11;
    mode.slots[0].reset();
    if (mode.selected() || mode.cycle(ChaseView::bumper))
        return 14;
    if (argc == 2) {
        auto local = VehicleViews::load(argv[1]);
        if (!local) {
            std::cerr << local.error() << '\n';
            return 6;
        }
        for (uint32_t id : {118u, 266u, 236u}) {
            mode.select(*local, id, 1);
            mode.input = {};
            if (!mode.cycle(ChaseView::bumper) || !mode.selected() ||
                mode.selected()->type != 23)
                return 7;
            auto p = mode.selected()->local;
            std::cout << id << " eye " << p.eye[0] << "," << p.eye[1] << ","
                      << p.eye[2] << "\n";
            mode.input.rear_view = true;
            if (!mode.selected() || mode.selected()->type != 43 ||
                mode.selected()->local.target[2] >=
                    mode.selected()->local.eye[2])
                return 8;
            if (!mode.cycle(ChaseView::bumper) || !mode.selected() ||
                mode.selected()->type != 44 || mode.cycle(ChaseView::bumper))
                return 9;
        }
        std::cout << local->size() << " vehicle views\n";
    }
    std::cout << "bounded views and cycle OK\n";
    return 0;
}
