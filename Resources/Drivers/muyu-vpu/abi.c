#include <uke/soc_arb_if.h>

_Static_assert(UKE_SOC_ARB_INTERFACE_VERSION == 1, "arbiter ABI version");
_Static_assert(sizeof(UKE_SOC_ARB_INTERFACE) == 0xb0, "arbiter ABI size");
_Static_assert(sizeof(UKE_ARB_SMMU_REQ) == 40, "request size");
_Static_assert(sizeof(UKE_ARB_SMMU_GRANT) == 32, "grant size");
_Static_assert(__builtin_offsetof(UKE_ARB_SMMU_GRANT, CbPhysBase) == 16, "grant address");
_Static_assert(__builtin_offsetof(UKE_ARB_SMMU_REQ, IovaBase) == 8, "IOVA base");
_Static_assert(__builtin_offsetof(UKE_ARB_SMMU_REQ, TlbDomain) == 32, "TLB domain");
_Static_assert(__builtin_offsetof(UKE_ARB_SMMU_REQ, AllowReuseExisting) == 38, "reuse");
_Static_assert(UKE_SMMU_MODE_STAGE1_LPAE == 1, "Stage 1 translation");

#define CHECK_SLOT(member, offset) \
    _Static_assert(0x58 + __builtin_offsetof(UKE_SOC_ARB_INTERFACE, member) == offset, #member)

CHECK_SLOT(RegisterClient, 0x78);
CHECK_SLOT(UnregisterClient, 0x80);
CHECK_SLOT(VoteArc, 0x90);
CHECK_SLOT(VoteBcm, 0x98);
CHECK_SLOT(SmmuAcquire, 0xc0);
CHECK_SLOT(SmmuBindExtraSid, 0xc8);
CHECK_SLOT(SmmuRelease, 0xd0);
