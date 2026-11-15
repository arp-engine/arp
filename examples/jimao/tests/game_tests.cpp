#include "../game.h"

#include <cassert>
#include <cmath>
#include <cstdio>

using namespace arp::jimao;

int main(int argc, char** argv)
{
    assert(argc >= 2);
    Level level;
    level.load(argv[1]);
    Game game(level);
    assert(game.phase == Phase::Title && game.cutCount() == 0);
    Input input;
    input.start = true;
    game.update(input, .016f);
    assert(game.phase == Phase::Playing);
    input = {};
    input.forward = 1;
    auto before = game.position;
    game.update(input, .1f);
    assert(arp::core::length(game.position - before) > .2f);
    input = {};
    input.pause = true;
    game.update(input, .016f);
    assert(game.phase == Phase::Paused);
    before = game.position;
    input = {};
    input.forward = 1;
    game.update(input, .1f);
    assert(arp::core::length(game.position - before) == 0);
    input = {};
    input.pause = true;
    game.update(input, .016f);
    game.enemies = {};
    game.enemies[0] = {{game.eye().x, game.eye().y, game.eye().z - 8}, EnemyKind::Gull, 56};
    game.yaw = game.pitch = 0;
    assert(game.shoot());
    assert(game.hits == 1 && game.ammo == 29);
    assert(!game.shoot());
    input = {};
    input.reload = true;
    game.update(input, .1f);
    assert(game.reloadTimer > 0);
    for (int i = 0; i < 22; ++i) {
        input = {};
        game.update(input, .1f);
    }
    assert(game.ammo == 30 && game.reserve == 149);
    // Same simulation and authored bindings drive the whole mission smoke.
    for (int relay = 0; relay < 3; ++relay) {
        game.position = game.relays[relay].position;
        for (int frame = 0; frame < 150; ++frame) {
            input = {};
            input.interact = true;
            game.update(input, 1.f / 60);
            for (auto& enemy : game.enemies)
                enemy.health = 0;
        }
        assert(game.relays[relay].cut);
    }
    game.position = level.extraction;
    game.update({}, .016f);
    assert(game.phase == Phase::Complete);
    game.reset();
    game.damage(100);
    assert(game.phase == Phase::Dead);
    input = {};
    input.start = true;
    game.update(input, .016f);
    assert(game.phase == Phase::Playing && game.health == 100 && game.cutCount() == 0);
    game.reset();
    input = {};
    input.fire = true;
    for (int i = 0; i < 60; ++i)
        game.update(input, 1.f / 60);
    assert(game.shots >= 12 && game.shots <= 13);
    bool rejected = false;
    try {
        game.update({}, .2f);
    } catch (...) {
        rejected = true;
    }
    assert(rejected);
    assert(level.blocked({-19.45f, 0, -5.12f}, .32f, 1.8f));
    assert(level.occluded({-19.45f, 1.5f, 0}, {0, 0, -1}, 12));
    // The authored rotated container uses the same OBB in collision and hitscan.
    assert(level.blocked({-22.6f, 0, -19.2f}, .32f, 1.8f));
    const auto ray = level.rayDistance({-19.45f, 1.5f, 0}, {0, 0, -1}, 12);
    assert(ray > 3.8f && ray < 4.1f);
    game.reset();
    input = {};
    input.forward = 1;
    game.update(input, .01f);
    assert(game.speed > .3f && game.speed < .4f);
    for (int i = 0; i < 20; ++i)
        game.update(input, .016f);
    assert(game.speed > 3.7f && game.speed < 3.9f);
    game.update({}, .016f);
    assert(arp::core::length(game.velocity) < 3.5f);
    game.reset();
    input = {};
    input.ads = true;
    for (int i = 0; i < 12; ++i)
        game.update(input, .016f);
    assert(game.ads == 1 && game.fov < 74 && game.fov > 52);
    for (int i = 0; i < 25; ++i)
        game.update(input, .016f);
    assert(game.fov < 54);
    game.reset();
    input = {};
    input.jump = true;
    game.update(input, .016f);
    assert(!game.grounded && game.verticalVelocity > 6);
    for (int i = 0; i < 100; ++i)
        game.update({}, .016f);
    assert(game.grounded && game.position.y == 0);
    game.reset();
    game.ammo = 0;
    input = {};
    input.reload = true;
    game.update(input, .01f);
    assert(game.emptyReload && game.reloadDuration == 2.72f);
    for (int i = 0; i < 13; ++i)
        game.update({}, .1f);
    assert(game.ammo == 0);
    game.update({}, .1f);
    assert(game.ammo == 30 && game.reserve == 120 && game.reloadTimer > 1);
    for (int i = 0; i < 14; ++i)
        game.update({}, .1f);
    assert(game.reloadTimer == 0);
    game.reset();
    game.ammo = 0;
    input = {};
    input.fire = true;
    for (int i = 0; i < 4; ++i)
        game.update(input, .1f);
    assert(game.reloadTimer > 0 && game.emptyReload);
    std::puts("PASS Jimao gameplay contracts and complete mission smoke");
}
