#include "../fixtures/original_device_native_loss_observer_contract_fixture.h"
#include "../fixtures/original_observed_native_loss_binding_fixture.h"
#include "../fixtures/original_typed_cold_command_fixture.h"
#include "../fixtures/original_typed_issuer_preparation_fixture.h"
#include "rhi/backends/null/null_backend.h"

namespace arp::test {
void verifyNullHiddenFrameContracts1()
{
    arp::test::OriginalTypedColdCommandFixture::verifyContract();
    arp::test::OriginalDeviceNativeLossObserverContractFixture::verify();
    arp::test::OriginalObservedNativeLossBindingFixture::verifyContract();
    arp::test::OriginalTypedIssuerPreparationFixture::verifyContract();
}
} // namespace arp::test
