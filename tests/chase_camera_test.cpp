// Chase camera of the native client: placement behind the body,
// yaw follow time constant, split-step independence, rear and side looks,
// bumper view, vertical lag, ground clearance and refusals.
#include "tdur/game/chase_camera.hpp"

#include <cmath>
#include <iostream>
#include <numbers>

using namespace tdur::game;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}
bool near(double a, double b, double e = 1e-9) { return std::abs(a - b) < e; }

CameraTarget Heading(double yaw, CameraVector position = {0, 0, 0}) {
    return {position, {std::sin(yaw), 0, std::cos(yaw)}, {0, 1, 0}};
}

class Wall final : public CameraGround {
  public:
    std::optional<double> height(double, double z) const override {
        return z < -3 ? std::optional<double>(5.0) : std::optional<double>(0.0);
    }
};

void placement() {
    auto camera = ChaseCamera::create();
    check(bool(camera), "default camera is created");
    const ChaseCameraConfig config;
    camera->reset(Heading(0, {10, 2, 20}), nullptr);
    const auto& p = camera->pose();
    check(near(p.eye[0], 10) && near(p.eye[1], 2 + config.rigs[0].height) &&
              near(p.eye[2], 20 - config.rigs[0].distance),
          "reset puts the eye behind and above the body");
    check(near(p.target[2], 20 + config.rigs[0].look_ahead) &&
              near(p.target[1], 2 + config.rigs[0].look_height),
          "the aimed point is ahead of the body");
    // Straight motion at 70 m/s: the distance stays rigid.
    bool rigid = true;
    for (int i = 1; i <= 450; ++i) {
        const double z = 20 + 70.0 * i / 90.0;
        const auto pose =
            camera->step(Heading(0, {10, 2, z}), {}, 1.0 / 90, nullptr);
        rigid = rigid && pose &&
                near(pose->eye[2], z - config.rigs[0].distance, 1e-9);
    }
    check(rigid, "straight motion keeps the chase distance exactly");
}

void yaw_follow() {
    auto camera = ChaseCamera::create();
    camera->reset(Heading(0), nullptr);
    const double tau = ChaseCameraConfig{}.heading_seconds;
    const double target = std::numbers::pi / 2;
    const auto steps = int(std::lround(tau * 90));
    for (int i = 0; i < steps; ++i)
        (void)camera->step(Heading(target), {}, 1.0 / 90, nullptr);
    const double expected = target * (1 - std::exp(-steps / 90.0 / tau));
    check(near(camera->heading(), expected, 1e-9),
          "yaw follows with the declared time constant");
    for (int i = 0; i < steps * 6; ++i)
        (void)camera->step(Heading(target), {}, 1.0 / 90, nullptr);
    check(near(camera->heading(), target, 0.01), "yaw catches up");

    auto a = ChaseCamera::create(), b = ChaseCamera::create();
    a->reset(Heading(0), nullptr);
    b->reset(Heading(0), nullptr);
    for (int i = 0; i < 90; ++i)
        (void)a->step(Heading(1.0), {}, 1.0 / 90, nullptr);
    for (int i = 0; i < 180; ++i)
        (void)b->step(Heading(1.0), {}, 1.0 / 180, nullptr);
    check(near(a->heading(), b->heading(), 1e-12),
          "the follow does not depend on how the time is split");

    auto w = ChaseCamera::create();
    w->reset(Heading(3.0), nullptr);
    (void)w->step(Heading(-3.0), {}, 10.0, nullptr);
    check(!w->step(Heading(-3.0), {}, 10.0, nullptr),
          "dt above one second refused");
    for (int i = 0; i < 900; ++i)
        (void)w->step(Heading(-3.0), {}, 1.0 / 90, nullptr);
    check(near(w->heading(), -3.0, 1e-6),
          "the yaw wraps through pi the short way");
}

void looks_and_views() {
    auto camera = ChaseCamera::create();
    const ChaseCameraConfig config;
    camera->reset(Heading(0), nullptr);
    CameraInput rear;
    rear.rear_view = true;
    const auto back = camera->step(Heading(0), rear, 1.0 / 90, nullptr);
    check(back && near(back->eye[2], config.rigs[0].distance) &&
              back->target[2] < 0,
          "rear view looks back from ahead of the body");
    CameraInput right;
    right.look_horizontal = 1;
    const auto side = camera->step(Heading(0), right, 1.0 / 90, nullptr);
    check(side && near(side->eye[0], -config.rigs[0].distance, 1e-9) &&
              side->target[0] > 0,
          "full right look aims along +x");

    check(camera->view() == ChaseView::far_chase, "starts on the far chase");
    camera->cycle_view();
    check(camera->view() == ChaseView::near_chase, "then the near chase");
    const auto close = camera->step(Heading(0), {}, 1.0 / 90, nullptr);
    check(close && near(close->eye[2], -config.rigs[1].distance) &&
              near(close->eye[1], config.rigs[1].height, 1e-9),
          "near chase rig distance and height");
    camera->cycle_view();
    check(camera->view() == ChaseView::bumper, "then the bumper view");
    CameraTarget tilted = Heading(0.5, {1, 2, 3});
    const auto bumper = camera->step(tilted, {}, 1.0 / 90, nullptr);
    check(
        bumper &&
            near(bumper->eye[0], 1 - std::sin(0.5) * config.rigs[2].distance) &&
            near(bumper->eye[1], 2 + config.rigs[2].height) &&
            near(bumper->eye[2], 3 - std::cos(0.5) * config.rigs[2].distance),
        "bumper eye is fixed to the body, ahead of its origin");
    check(bumper && bumper->target[2] > bumper->eye[2],
          "bumper view looks forward");
    camera->cycle_view();
    check(camera->view() == ChaseView::far_chase, "views cycle");
}

void vertical_and_ground() {
    auto camera = ChaseCamera::create();
    const ChaseCameraConfig config;
    camera->reset(Heading(0), nullptr);
    const auto up = camera->step(Heading(0, {0, 1, 0}), {}, 1.0 / 90, nullptr);
    const double lag = std::exp(-1.0 / 90 / config.height_seconds);
    check(up && near(up->eye[1], 1 + config.rigs[0].height - lag),
          "the eye lags a sudden rise of the body");
    for (int i = 0; i < 180; ++i)
        (void)camera->step(Heading(0, {0, 1, 0}), {}, 1.0 / 90, nullptr);
    check(near(camera->pose().eye[1], 1 + config.rigs[0].height, 1e-5),
          "then catches up");
    const auto jump =
        camera->step(Heading(0, {0, 50, 0}), {}, 1.0 / 90, nullptr);
    check(jump && near(jump->eye[1], 50 + config.rigs[0].height - 2.0),
          "the lag is clamped to two metres");

    Wall wall;
    auto c2 = ChaseCamera::create();
    c2->reset(Heading(0), &wall);
    check(near(c2->pose().eye[1], 5 + config.clearance),
          "the eye stays above the ground behind the car");
    check(!c2->step(Heading(0, {0, std::nan(""), 0}), {}, 1.0 / 90, &wall),
          "a non-finite target is refused");
    check(near(c2->pose().eye[1], 5 + config.clearance),
          "a refusal leaves the camera unchanged");

    ChaseCameraConfig bad;
    bad.heading_seconds = 0;
    check(!ChaseCamera::create(bad), "zero time constant refused");

    CameraPose a, b;
    b.eye = {2, 4, 6};
    b.target = {1, 1, 1};
    const auto mid = blend_camera(a, b, 0.5);
    check(mid.eye == CameraVector{1, 2, 3} &&
              mid.target == CameraVector{0.5, 0.5, 1.0},
          "camera poses blend linearly");
}
} // namespace

int main() {
    placement();
    yaw_follow();
    looks_and_views();
    vertical_and_ground();
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
