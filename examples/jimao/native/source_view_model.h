#pragma once

#include "source_glove.h"
#include "source_scene_builder.h"
#include "source_weapon.h"
#include "source_weapon_geometry.h"

namespace arp::jimao::native {
// dm model assembly. All geometry and the worn marking atlas are generated
// during scene admission; frame updates only mutate admitted streams.
class SourceViewModel final {
public:
    SourceViewModel(SourceSceneBuilder&, const SourceWeaponGeometry&, GeometryBudget, CanvasBudget);
    void update(const WeaponAnimation&, const PlayerCameraState&, bool visible);

private:
    enum Group : unsigned {
        Receiver = 1,
        Bolt,
        Magazine,
        Round,
        RightHand,
        Index,
        LeftHand,
        Sight,
        Flash,
        Markings
    };

    SourceSceneBuilder& scene_;
    unsigned instance_;
    WeaponTransform right_;
    PropEffect flash_;
    double lastFinger_ = -1;
};
} // namespace arp::jimao::native
