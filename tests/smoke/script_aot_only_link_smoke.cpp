#include "script/aot/aot_v5.h"

int main()
{
    arp::script::ScriptAotPackageRegistry registry;
    const auto host = registry.registrationHost();
    return host.contractVersion == arp::script::kAotContractVersion
            && host.registerPackage != nullptr
        ? 0
        : 1;
}
