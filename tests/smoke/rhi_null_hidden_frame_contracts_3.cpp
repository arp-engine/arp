#include "../fixtures/original_typed_native_loss_registration_fixture.h"
#include "../fixtures/original_typed_usage_projection_fixture.h"
#include "../fixtures/typed_shader_usage_scope_contract_fixture.h"
#include "rhi/backends/null/null_backend.h"

namespace arp::test {
void verifyNullHiddenFrameContracts3()
{
    arp::test::TypedShaderUsageScopeContractFixture::verifyContract();
    arp::test::OriginalTypedUsageProjectionFixture::verifyContract();
    arp::test::OriginalTypedNativeLossRegistrationFixture::verifyContract();
    arp::test::OriginalTypedNativeLossRegistrationFixture::verifyGate([]() {
        return arp::rhi::createNullDevice();
    });
}
} // namespace arp::test
