#include "../fixtures/original_command_sampler_custody_fixture.h"
#include "../fixtures/original_typed_cold_admission_fixture.h"
#include "../fixtures/original_typed_dependency_decision_fixture.h"
#include "../fixtures/original_typed_native_payload_fixture.h"
#include "rhi/backends/null/null_backend.h"

namespace arp::test {
void verifyNullHiddenFrameContracts0()
{
    arp::test::OriginalCommandSamplerCustodyFixture::verify([]() {
        return arp::rhi::createNullDevice();
    });
    arp::test::OriginalTypedDependencyDecisionFixture::verifyContract();
    arp::test::OriginalTypedNativePayloadFixture::verifyContract();
    arp::test::OriginalTypedColdAdmissionFixture::verifyContract();
}
} // namespace arp::test
