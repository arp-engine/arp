#include "rhi/frontend/bindless/bindless_shader_package.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/gpu_bindless.h"

namespace arp::rhi {

bool BindlessAuthorization::current() const noexcept
{
    return lifetime_.isCurrent() && package_ && package_->sharedOwnerMatches(package_);
}

} // namespace arp::rhi
