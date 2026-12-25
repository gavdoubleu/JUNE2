#pragma once

#ifdef USE_MPI

#include <memory>

#include "simulation/follow_rules/follow_exchange.h"

namespace june {

// The exchange over MPI, used by makeFollowExchange. The domain manager must
// outlive the result.
std::unique_ptr<FollowExchange> makeMpiFollowExchange(
    const DomainManager& domain_mgr);

}  // namespace june

#endif  // USE_MPI
