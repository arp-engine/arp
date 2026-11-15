#include "../fixtures/original_geometry_readback_composition_fixture.h"
#include "../fixtures/original_typed_attachment_dependency_probe_fixture.h"
#include "../fixtures/original_typed_native_cold_contract_fixture.h"
#include "../fixtures/original_typed_native_execution_fixture.h"
#include "rhi/backends/null/null_backend.h"

namespace arp::test {
void verifyNullHiddenFrameContracts2()
{
    arp::test::OriginalTypedNativeExecutionFixture::verifyContract();
    arp::test::OriginalTypedAttachmentDependencyProbeFixture::verifyContract();
    arp::test::OriginalTypedNativeColdContractFixture::verifyContract();
    arp::test::OriginalGeometryReadbackCompositionFixture::verifyContract();
}
} // namespace arp::test
