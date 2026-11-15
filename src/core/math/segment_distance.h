#pragma once

#include "core/math/math.h"

namespace arp::core {
// Closest squared distance of two closed segments. The caller supplies its
// coordinate-domain squared degeneracy threshold; endpoints must be finite.
inline double segmentDistanceSquared(Vec3 a,Vec3 b,Vec3 c,Vec3 d,double degeneracySquared)
{
    const auto u=b-a,v=d-c,w=a-c;
    const auto dot64=[](Vec3 p,Vec3 q){return double(p.x)*q.x+double(p.y)*q.y+double(p.z)*q.z;};
    const double uu=dot64(u,u),vv=dot64(v,v),vw=dot64(v,w);double s,t;
    const auto clamp=[](double x){return std::clamp(x,0.,1.);};
    if(uu<=degeneracySquared && vv<=degeneracySquared)return dot64(w,w);
    if(uu<=degeneracySquared){s=0;t=clamp(vw/vv);}
    else {const double uw=dot64(u,w);if(vv<=degeneracySquared){t=0;s=clamp(-uw/uu);}
        else {const double uv=dot64(u,v),determinant=uu*vv-uv*uv;
            s=determinant>degeneracySquared?clamp((uv*vw-uw*vv)/determinant):0;t=(uv*s+vw)/vv;
            if(t<0){t=0;s=clamp(-uw/uu);}else if(t>1){t=1;s=clamp((uv-uw)/uu);}}}
    const double x=w.x+u.x*s-v.x*t,y=w.y+u.y*s-v.y*t,z=w.z+u.z*s-v.z*t;return x*x+y*y+z*z;
}
} // namespace arp::core
