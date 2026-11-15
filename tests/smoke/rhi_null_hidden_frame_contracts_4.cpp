#include "../fixtures/original_descriptor_native_identity_fixture.h"
#include "../fixtures/original_whole_descriptor_write_fixture.h"
#include "../fixtures/webgpu_canonical_cold_admission_fixture.h"
#include "rhi/backends/null/null_backend.h"

namespace arp::test {
void verifyNullHiddenFrameContracts4()
{
    arp::test::OriginalDescriptorNativeIdentityFixture::verifyContract();
    arp::test::OriginalWholeDescriptorWriteFixture::verifyContract();
    arp::test::WebGpuCanonicalColdAdmissionFixture::verifyContract();
}
} // namespace arp::test
